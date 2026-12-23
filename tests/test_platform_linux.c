// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Tests for Linux platform integration, the counterpart of test_platform_win.c, built on Linux alone: what
// Diffractor says where Delete moves items to the freedesktop.org Trash, the commands it leaves out where their service
// is a stand-in, Eject among them, how it finds and lists a drive where a drive is named by its mount point, and that
// its executable exports none of its static libraries' symbols; the file operations and settings saves libdesktop makes
// on Linux, some failed on purpose through its Linux test seams; and what only Linux builds, since only it has FFmpeg's
// encoders - the movie writer, AV1 by libaom and AAC in an MP4, read back through the application's own media reader
// and FFmpeg's, and the screen recorder that polls a window's own pixels, run over frames made here and asked for by
// the test as the UI thread.

#include "test.h"
#include "test_fixtures.h"
#include "test_runner.h"

#if defined(__linux__)

#include "app.h"
#include "app_commands.h"
#include "app_record.h"
#include "app_text.h"
#include "app_util.h"
#include "av_format.h"
#include "av_movie_writer.h"
#include "libdesktop/platform/app.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/settings.h"
#include "libdesktop/sys/transfer.h"
#include "libdesktop/sys/volume.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/text/wildcard.h"
#include "model_movie.h"
#include "model_search.h"
#include "view_movie.h"

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum
{
	TEST_RATE = 48000
};

static bool path_exists_now(dd_string path)
{
	sys_file_info fi;
	return sys_path_info(path, &fi, NULL) == DD_OK;
}

static dd_string combine_path(dd_string folder, dd_string name, dd_slice_u8 out)
{
	return df_path_combine(folder, name, out);
}

// Where Delete moves items to the freedesktop.org Trash, every text that says where an item went names the Trash,
// and none keeps the Recycle Bin or the Windows that recycles.
static void should_say_trash_where_delete_goes_to_the_trash(dd_test* t)
{
	const sys_environment_facts facts = sys_environment_facts_now();
	df_expect_bool_eq(t, true, df_wastebasket_is_trash((sys_os_family)facts.family),
	                  "this desktop's wastebasket is a Trash", __FILE__, __LINE__);

	const df_text_id texts[][2] = {
		{DF_T_IMPORT_REPLACE_WARNING, DF_T_IMPORT_REPLACE_WARNING_TRASH},
		{DF_T_OPTIONS_CONFIRM_DEL, DF_T_OPTIONS_CONFIRM_DEL_TRASH},
		{DF_T_SYNC_DELETE_WARNING, DF_T_SYNC_DELETE_WARNING_TRASH},
		{DF_T_DELETE_NO_RECYCLE_WARNING, DF_T_DELETE_NO_TRASH_WARNING},
	};

	for (size_t i = 0; i < sizeof texts / sizeof texts[0]; ++i)
	{
		const df_text_id chosen = df_wastebasket_text(texts[i][0], texts[i][1]);
		const dd_string chosen_sv = df_tt(chosen);
		df_expect_bool_eq(t, true, chosen == texts[i][1], "the Trash's words are the ones chosen", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, txt_contains(chosen_sv, df_cs("Trash")), "they name the Trash", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(
			t, false, txt_contains(chosen_sv, df_cs("recycle")) || txt_contains(chosen_sv, df_cs("Windows")),
			"and neither a Recycle Bin nor Windows", __FILE__, __LINE__);
	}

	// What the Trash cannot take - a network mount, a Windows drive under WSL, a memory file system - is not said to
	// be on a network path, which would be wrong for two of the three.
	df_expect_text_eq(t,
	                  df_cs("These items cannot be moved to the Trash. They will be permanently deleted and cannot be "
	                        "recovered."),
	                  df_tt(df_wastebasket_text(DF_T_DELETE_NO_RECYCLE_WARNING, DF_T_DELETE_NO_TRASH_WARNING)),
	                  "the delete that cannot be undone", __FILE__, __LINE__);

	const df_plural_id info = df_wastebasket_plural(DF_P_DELETE_INFO_FMT, DF_P_DELETE_INFO_TRASH_FMT);
	df_expect_bool_eq(t, true, info == DF_P_DELETE_INFO_TRASH_FMT,
	                  "so is the Trash's account of what Delete will do", __FILE__, __LINE__);

	uint8_t one_buf[DF_LINE_CAP];
	const dd_string one = df_format_plural_named(info, df_cs("photo.jpg"), 1, 0, 0, dd_slice_of(one_buf, sizeof one_buf));
	df_expect_text_eq(t, df_cs("photo.jpg will be moved to the Trash."), one, "one item", __FILE__, __LINE__);

	uint8_t many_buf[DF_LINE_CAP];
	const dd_string many =
		df_format_plural_named(info, df_cs("photo.jpg"), 3, (uint64_t)3 * 1024, 0, dd_slice_of(many_buf, sizeof many_buf));
	df_expect_bool_eq(
		t, true,
		txt_str_starts(many, df_cs("3 items (")) && txt_str_ends(many, df_cs(") will be moved to the Trash.")),
		"and several, with their size", __FILE__, __LINE__);
}

// scan_drives lists removable drives on Linux as on Windows, so a command that ejected would offer them and fail:
// it is absent instead.
static void should_offer_no_eject_where_the_platform_has_none(dd_test* t)
{
	df_expect_bool_eq(t, false, df_platform_can_eject(), "Linux cannot eject a drive", __FILE__, __LINE__);

	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}

	df_commands_update_state();

	df_expect_bool_eq(t, true, df_command_name(DF_CMD_TOOL_EJECT).len > 0, "Eject is a command of the application",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_command_visible(DF_CMD_TOOL_EJECT), "it is absent from the interface, not dimmed",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_command_enabled(DF_CMD_TOOL_EJECT), "and nothing runs it", __FILE__, __LINE__);

	df_test_fixture_destroy(fx);
}

// Printing, the desktop background, the properties sheet, scanning and mail are stand-ins on Linux, and Share
// without a share sheet is a mail draft: each command is absent rather than a button that does nothing.
static void should_offer_no_command_whose_service_is_a_stand_in(dd_test* t)
{
	df_test_fixture* fx = df_test_fixture_create(t, DF_ASYNC_DEFERRED);
	if (!df_expect_bool_eq(t, true, fx != NULL, "fixture created", __FILE__, __LINE__))
	{
		return;
	}

	df_commands_update_state();

	const df_command ids[] = {
		DF_CMD_PRINT,     DF_CMD_TOOL_DESKTOP_BACKGROUND, DF_CMD_TOOL_FILE_PROPERTIES,
		DF_CMD_TOOL_SCAN, DF_CMD_TOOL_SHARE,
	};

	for (size_t i = 0; i < sizeof ids / sizeof ids[0]; ++i)
	{
		const df_command id = ids[i];
		const dd_string cmd_text = df_command_text(id);
		char msg[DF_LINE_CAP];
		df_expect_bool_eq(t, true, df_command_name(id).len > 0, "the command exists", __FILE__, __LINE__);
		(void)snprintf(msg, sizeof msg, "it is absent from the interface: %.*s", (int)cmd_text.len,
		               (const char*)cmd_text.p);
		df_expect_bool_eq(t, false, df_command_visible(id), msg, __FILE__, __LINE__);
		(void)snprintf(msg, sizeof msg, "and nothing runs it: %.*s", (int)cmd_text.len, (const char*)cmd_text.p);
		df_expect_bool_eq(t, false, df_command_enabled(id), msg, __FILE__, __LINE__);
	}

	df_test_fixture_destroy(fx);
}

static uint64_t read_elf_field(const uint8_t* block, size_t offset, size_t size)
{
	uint64_t value = 0;
	memcpy(&value, block + offset, size);
	return value;
}

static uint8_t* read_exe_block(sys_file* f, uint64_t offset, uint64_t size)
{
	if (size == 0)
	{
		return NULL;
	}
	uint8_t* buf = (uint8_t*)dd_alloc(df_alloc(), (size_t)size);
	if (buf == NULL)
	{
		return NULL;
	}
	size_t got = 0;
	if (sys_file_read_at(f, offset, dd_slice_of(buf, (size_t)size), &got, NULL) != DD_OK || got != (size_t)size)
	{
		dd_free(df_alloc(), buf, (size_t)size);
		return NULL;
	}
	return buf;
}

// The names the running executable defines in its dynamic symbol table, read from its own ELF file.
static void exported_symbols_of_this_executable(dd_test* t, df_array* out_names, dd_arena* arena)
{
	sys_file f = {0};
	const sys_open_mode mode = {SYS_ACCESS_READ, SYS_OPEN_EXISTING, SYS_SHARE_ALL, 0, false};
	if (!DD_EXPECT_OK(t, sys_file_open(df_cs("/proc/self/exe"), mode, &f, NULL)))
	{
		return;
	}

	uint8_t* header = read_exe_block(&f, 0, 64);
	if (header == NULL)
	{
		sys_file_close(&f);
		return;
	}

	df_expect_text_ieq(t, df_cs("ELF"), dd_string_make(header + 1, 3), "an ELF executable", __FILE__, __LINE__);

	const uint64_t section_size = read_elf_field(header, 58, 2);
	const uint64_t section_count = read_elf_field(header, 60, 2);
	const uint64_t shoff = read_elf_field(header, 40, 8);
	dd_free(df_alloc(), header, 64);

	const uint64_t sections_bytes = section_size * section_count;
	uint8_t* sections = read_exe_block(&f, shoff, sections_bytes);
	if (sections == NULL)
	{
		sys_file_close(&f);
		return;
	}

	size_t tables = 0;
	for (uint64_t i = 0; i < section_count; ++i)
	{
		const uint8_t* section = sections + i * section_size;
		if (read_elf_field(section, 4, 4) != 11)
		{
			continue; // SHT_DYNSYM
		}

		const uint64_t sym_off = read_elf_field(section, 24, 8);
		const uint64_t sym_size = read_elf_field(section, 32, 8);
		const uint64_t str_idx = read_elf_field(section, 40, 4);
		const uint8_t* strings_section = sections + str_idx * section_size;
		const uint64_t str_off = read_elf_field(strings_section, 24, 8);
		const uint64_t str_size = read_elf_field(strings_section, 32, 8);

		uint8_t* symbols = read_exe_block(&f, sym_off, sym_size);
		uint8_t* strings = read_exe_block(&f, str_off, str_size);
		tables += 1;

		if (symbols != NULL && strings != NULL)
		{
			// The first entry is the null symbol; a section index of zero marks a name the executable imports.
			for (size_t at = 24; at + 24 <= (size_t)sym_size; at += 24)
			{
				if (read_elf_field(symbols + at, 6, 2) != 0)
				{
					const uint64_t name_off = read_elf_field(symbols + at, 0, 4);
					if (name_off < str_size)
					{
						const char* raw = (const char*)(strings + name_off);
						const uint64_t avail = str_size - name_off;
						const size_t max_len = avail < DF_MESSAGE_CAP ? (size_t)avail : DF_MESSAGE_CAP;
						const size_t len = strnlen(raw, max_len);
						if (len >= DF_MESSAGE_CAP || len == max_len)
						{
							(void)DD_EXPECT(t, len < max_len);
							continue;
						}
						uint8_t* copy = (uint8_t*)dd_arena_alloc(arena, len + 1, 1);
						if (copy != NULL)
						{
							memcpy(copy, raw, len);
							copy[len] = '\0';
							dd_string* slot = (dd_string*)df_array_push(out_names);
							if (slot != NULL)
							{
								*slot = dd_string_make(copy, len);
							}
						}
					}
				}
			}
		}

		if (symbols != NULL)
		{
			dd_free(df_alloc(), symbols, (size_t)sym_size);
		}
		if (strings != NULL)
		{
			dd_free(df_alloc(), strings, (size_t)str_size);
		}
	}

	dd_free(df_alloc(), sections, (size_t)sections_bytes);
	sys_file_close(&f);

	df_expect_i32_eq(t, 1, (int32_t)tables, "dynamic symbol tables in the executable", __FILE__, __LINE__);
}

// libpng, zlib, bzip2 and Brotli are linked statically and also named by the FreeType, libcurl and GLib the
// executable loads, which the linker exports a symbol for unless told not to. Each of those libraries then binds to
// Diffractor's copy, and libdecor's GTK plugin is refused on a desktop that draws no window frames itself.
static void should_not_export_the_symbols_of_its_static_libraries(dd_test* t)
{
	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 65536);
	df_array names;
	df_array_init(&names, sizeof(dd_string));
	exported_symbols_of_this_executable(t, &names, &arena);

	const dd_string prefixes[] = {
		df_cs("png_"),  df_cs("jpeg_"),   df_cs("inflate"),  df_cs("deflate"),
		df_cs("BZ2_"),  df_cs("Brotli"),  df_cs("sqlite3_"), df_cs("lzma_"),
	};

	uint8_t exported_buf[DF_MESSAGE_CAP];
	exported_buf[0] = '\0';
	dd_slice_u8 exported_slice = dd_slice_of(exported_buf, sizeof exported_buf);

	for (size_t i = 0; i < names.count; ++i)
	{
		const dd_string name = *(const dd_string*)df_array_at(&names, i);
		for (size_t j = 0; j < sizeof prefixes / sizeof prefixes[0]; ++j)
		{
			if (txt_str_starts(name, prefixes[j]))
			{
				df_text_append(exported_slice, name);
				df_text_append(exported_slice, df_cs(" "));
				break;
			}
		}
	}

	df_expect_text_ieq(t, df_string_empty(), df_text_of(dd_view_u8_make(exported_buf, sizeof exported_buf)),
	                   "static library symbols the executable exports", __FILE__, __LINE__);

	df_array_free(&names);
	dd_arena_free(&arena);
}

static dd_string label_of_folder(const df_drive_label* labels, size_t label_count, dd_string folder)
{
	const dd_string names[] = {
		df_cs("Backup"), df_cs("Spare"), df_cs("Photos"), df_cs("Data"), df_cs("Archive"),
	};
	for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i)
	{
		char qbuf[128];
		(void)snprintf(qbuf, sizeof qbuf, "volume:%.*s", (int)names[i].len, (const char*)names[i].p);
		df_search search;
		df_search_init(&search);
		(void)df_search_parse(dd_string_cstr(qbuf), &search);
		if (search.term_count > 0 &&
		    df_match_volume_label(folder, (df_drive_label_view){labels, label_count}, &search.terms[0]))
		{
			return names[i];
		}
	}
	return df_string_empty();
}

// A Linux drive is named by its mount point and every one starts with '/', so the drive a folder is on is the one
// whose path holds it: not the one its first character names, and not a neighbour whose name merely starts the same.
static void should_find_the_drive_of_a_folder_by_its_path(dd_test* t)
{
	const df_drive_label labels[] = {
		{df_cs("/mnt/data/archive"), df_cs("Archive")},
		{df_cs("/media/zac/Backup 2"), df_cs("Spare")},
		{df_cs("/media/zac/Backup"), df_cs("Backup")},
		{df_cs("/media/zac/Photos"), df_cs("Photos")},
		{df_cs("/mnt/data"), df_cs("Data")},
	};
	const size_t label_count = sizeof labels / sizeof labels[0];
	df_expect_size_eq(t, 5, label_count, "each drive with a label has its own entry, and the root has none", __FILE__,
	                  __LINE__);

	df_expect_text_eq(t, df_cs("Backup"), label_of_folder(labels, label_count, df_cs("/media/zac/Backup/photos/2024")),
	                  "a folder on a drive", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Backup"), label_of_folder(labels, label_count, df_cs("/media/zac/Backup")),
	                  "and the drive itself", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Photos"), label_of_folder(labels, label_count, df_cs("/media/zac/Photos/2024")),
	                  "a folder on another", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Spare"), label_of_folder(labels, label_count, df_cs("/media/zac/Backup 2/photos")),
	                  "a drive whose name starts with another's", __FILE__, __LINE__);
	df_expect_text_eq(t, df_string_empty(),
	                  label_of_folder(labels, label_count, df_cs("/media/zac/Backup-old/photos")),
	                  "a folder beside a drive is not on it", __FILE__, __LINE__);
	df_expect_text_eq(t, df_string_empty(), label_of_folder(labels, label_count, df_cs("/media/zac/backup/photos")),
	                  "a path read as the file system reads it", __FILE__, __LINE__);
	df_expect_text_eq(t, df_string_empty(), label_of_folder(labels, label_count, df_cs("/home/zac/Pictures")),
	                  "a folder on a drive that has no label", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Data"), label_of_folder(labels, label_count, df_cs("/mnt/data/raw")),
	                  "a folder on a drive that holds another", __FILE__, __LINE__);
	df_expect_text_eq(t, df_cs("Archive"), label_of_folder(labels, label_count, df_cs("/mnt/data/archive/2020")),
	                  "and one on the drive inside it", __FILE__, __LINE__);
}

typedef struct test_drive_pack_draft
{
	dd_string name;
	dd_string vol_name;
} test_drive_pack_draft;

static void test_drive_pack_layout(dd_packer* p, const void* ctx)
{
	const test_drive_pack_draft* d = (const test_drive_pack_draft*)ctx;
	(void)dd_pack_space(p, sizeof(dd_block), 8);
	const dd_ref name_slot = dd_pack_space(p, sizeof(dd_ref), 4);
	const dd_ref vol_slot = dd_pack_space(p, sizeof(dd_ref), 4);
	dd_ref* name_ref = (dd_ref*)dd_packer_at(p, name_slot);
	dd_ref* vol_ref = (dd_ref*)dd_packer_at(p, vol_slot);
	const dd_ref nr = dd_pack_string(p, d->name);
	const dd_ref vr = dd_pack_string(p, d->vol_name);
	if (name_ref != NULL)
	{
		*name_ref = nr;
	}
	if (vol_ref != NULL)
	{
		*vol_ref = vr;
	}
}

// Import lists a card by its name, its label and what it holds. The desktop mounts a medium in a folder named for its
// label, so a name that is a path already says the label, and Import does not say it twice.
static void should_name_a_medium_once_where_import_lists_it(dd_test* t)
{
	_Alignas(8) uint8_t block_buf[512];
	dd_pack pack = dd_pack_into(dd_slice_of(block_buf, sizeof block_buf));
	test_drive_pack_draft draft = {df_cs("/media/zac/EOS_DIGITAL"), df_cs("EOS_DIGITAL")};
	const dd_block* blk = NULL;
	const dd_status packed = dd_pack_make(test_drive_pack_layout, &draft, SYS_DRIVES_MAGIC, SYS_DRIVES_VERSION, &pack,
	                                      &blk);
	if (!df_expect_bool_eq(t, true, packed == DD_OK && blk != NULL, "the drive draft packs", __FILE__, __LINE__))
	{
		return;
	}
	const dd_ref* refs = (const dd_ref*)(blk + 1);

	sys_drive card = {0};
	card.name = refs[0];
	card.vol_name = refs[1];
	card.used = (uint64_t)3 * 1024 * 1024 * 1024;

	uint8_t desc_buf[DF_LINE_CAP];
	const dd_string text = df_describe_import_drive(&card, blk, dd_slice_of(desc_buf, sizeof desc_buf));
	df_expect_bool_eq(t, true, txt_str_starts(text, df_cs("/media/zac/EOS_DIGITAL ")),
	                  "the card is listed by its mount point", __FILE__, __LINE__);
	const dd_string rest = dd_string_make(text.p + draft.name.len, text.len - draft.name.len);
	df_expect_bool_eq(t, false, txt_contains(rest, draft.vol_name), "and its label is not said again", __FILE__,
	                  __LINE__);

	draft.name = df_cs("/mnt/camera");
	pack = dd_pack_into(dd_slice_of(block_buf, sizeof block_buf));
	(void)dd_pack_make(test_drive_pack_layout, &draft, SYS_DRIVES_MAGIC, SYS_DRIVES_VERSION, &pack, &blk);
	refs = (const dd_ref*)(blk + 1);
	card.name = refs[0];
	card.vol_name = refs[1];
	const dd_string text2 = df_describe_import_drive(&card, blk, dd_slice_of(desc_buf, sizeof desc_buf));
	df_expect_bool_eq(t, true, txt_contains(text2, draft.vol_name),
	                  "a label the name does not carry is still said", __FILE__, __LINE__);
}

// Four saturated quadrants - red, green, blue and white - with a dark square that moves along the foot, so no two
// frames are alike, and a colour has room to be read in the middle of each quadrant. Pixels are stored blue first.
static df_image* make_test_frame(ld_size extent, int32_t step, uint8_t background)
{
	df_image* frame = df_image_create(DD_PIXEL_BGRX8, extent.width, extent.height);
	if (frame == NULL)
	{
		return NULL;
	}

	for (int32_t y = 0; y < extent.height; ++y)
	{
		uint8_t* line = frame->pixels.pixels + (ptrdiff_t)y * frame->pixels.stride;
		for (int32_t x = 0; x < extent.width; ++x)
		{
			const bool right = x >= extent.width / 2;
			const bool lower = y >= extent.height / 2;
			uint8_t b = 0;
			uint8_t g = 0;
			uint8_t r = 0;

			if (background > 0)
			{
				b = g = r = background;
			}
			else if (!right && !lower)
			{
				r = 255;
			}
			else if (right && !lower)
			{
				g = 255;
			}
			else if (!right && lower)
			{
				b = 255;
			}
			else
			{
				b = g = r = 255;
			}

			uint8_t* pixel = line + (size_t)x * 4;
			pixel[0] = b;
			pixel[1] = g;
			pixel[2] = r;
			pixel[3] = 0xff;
		}
	}

	const int32_t side = df_max_i32(4, extent.height / 10);
	const int32_t left = (step * 3) % df_max_i32(1, extent.width - side);

	for (int32_t y = extent.height - side - 2; y < extent.height - 2; ++y)
	{
		uint8_t* line = frame->pixels.pixels + (ptrdiff_t)y * frame->pixels.stride;
		for (int32_t x = left; x < left + side; ++x)
		{
			uint8_t* pixel = line + (size_t)x * 4;
			pixel[0] = pixel[1] = pixel[2] = 0x30;
		}
	}

	return frame;
}

// `frames` stereo sample frames of a 440 Hz tone, loud enough that nothing would call it quiet, from `first`.
static dd_status make_tone(int64_t first, int64_t frames, df_array* out_samples)
{
	df_array_init(out_samples, sizeof(int16_t));
	const dd_status st = df_array_reserve(out_samples, (size_t)frames * 2);
	if (st != DD_OK)
	{
		return st;
	}
	for (int64_t i = 0; i < frames; ++i)
	{
		const int16_t value = (int16_t)llround(10000.0 * sin(2.0 * 3.14159265358979323846 * 440.0 *
		                                                     (double)(first + i) / (double)TEST_RATE));
		int16_t* s0 = (int16_t*)df_array_push(out_samples);
		int16_t* s1 = (int16_t*)df_array_push(out_samples);
		if (s0 == NULL || s1 == NULL)
		{
			df_array_free(out_samples);
			return DD_NO_MEMORY;
		}
		*s0 = value;
		*s1 = value;
	}
	return DD_OK;
}

typedef struct movie_spec
{
	ld_size extent;
	int32_t frame_rate;
	int32_t frames;
	int32_t bitrate;
	bool with_audio;
} movie_spec;

static movie_spec default_movie_spec(void)
{
	movie_spec s;
	s.extent = (ld_size){320, 180};
	s.frame_rate = 30;
	s.frames = 90;
	s.bitrate = 1500000;
	s.with_audio = true;
	return s;
}

static df_movie_writer_request request_for(const movie_spec* spec, dd_string path)
{
	df_movie_writer_request request = {0};
	request.path = path;
	request.extent = spec->extent;
	request.frame_rate = spec->frame_rate;
	request.video_bitrate = spec->bitrate;
	request.with_audio = spec->with_audio;
	request.sample_rate = TEST_RATE;
	request.channels = 2;
	request.audio_bitrate = 192000;
	return request;
}

// The frames and sound of a render: each frame at its time, then the sound up to the next, counted from the sample
// the last chunk ended on.
static bool write_movie(df_movie_writer* writer, const movie_spec* spec)
{
	int64_t samples = 0;
	for (int32_t i = 0; i < spec->frames; ++i)
	{
		df_image* frame = make_test_frame(spec->extent, i, 0);
		if (frame == NULL)
		{
			return false;
		}
		const bool ok = df_movie_writer_write_frame(writer, frame, (double)i / (double)spec->frame_rate);
		df_image_release(frame);
		if (!ok)
		{
			return false;
		}
		if (!spec->with_audio)
		{
			continue;
		}

		const int64_t next = llround((double)(i + 1) / (double)spec->frame_rate * (double)TEST_RATE);
		df_array chunk;
		if (make_tone(samples, next - samples, &chunk) != DD_OK)
		{
			return false;
		}
		const bool audio_ok =
			df_movie_writer_write_audio(writer, (dd_view_i16){(const int16_t*)chunk.p, chunk.count},
		                                (double)samples / (double)TEST_RATE);
		df_array_free(&chunk);
		if (!audio_ok)
		{
			return false;
		}
		samples = next;
	}
	return true;
}

// What an MP4 holds, as FFmpeg's own demuxer reads it, packet by packet.
typedef struct movie_facts
{
	bool opened;
	char video_codec[64];
	char audio_codec[64];
	ld_size extent;
	int32_t pixel_format;
	int32_t color_primaries;
	int32_t color_transfer;
	int32_t color_space;
	int32_t color_range;
	int32_t video_packets;
	int32_t audio_packets;
	int32_t key_frames;
	// The most frames there are between one key frame and the next.
	int32_t longest_key_run;
	double video_seconds;
	double audio_seconds;
	int32_t audio_rate;
	int32_t audio_channels;
} movie_facts;

static movie_facts read_movie_facts(dd_string path)
{
	movie_facts facts = {0};
	facts.pixel_format = AV_PIX_FMT_NONE;

	char path_c[DF_PATH_CAP];
	df_text_copy(dd_slice_of((uint8_t*)path_c, sizeof path_c), path);

	AVFormatContext* format = NULL;
	if (avformat_open_input(&format, path_c, NULL, NULL) != 0)
	{
		return facts;
	}
	if (avformat_find_stream_info(format, NULL) < 0)
	{
		avformat_close_input(&format);
		return facts;
	}

	facts.opened = true;
	int32_t video_index = -1;
	int32_t audio_index = -1;

	for (uint32_t i = 0; i < format->nb_streams; ++i)
	{
		const AVCodecParameters* parameters = format->streams[i]->codecpar;
		if (parameters->codec_type == AVMEDIA_TYPE_VIDEO)
		{
			video_index = (int32_t)i;
			df_text_copy(dd_slice_of((uint8_t*)facts.video_codec, sizeof facts.video_codec),
			             dd_string_cstr(avcodec_get_name(parameters->codec_id)));
			facts.extent = (ld_size){parameters->width, parameters->height};
			facts.pixel_format = parameters->format;
			facts.color_primaries = parameters->color_primaries;
			facts.color_transfer = parameters->color_trc;
			facts.color_space = parameters->color_space;
			facts.color_range = parameters->color_range;
		}
		else if (parameters->codec_type == AVMEDIA_TYPE_AUDIO)
		{
			audio_index = (int32_t)i;
			df_text_copy(dd_slice_of((uint8_t*)facts.audio_codec, sizeof facts.audio_codec),
			             dd_string_cstr(avcodec_get_name(parameters->codec_id)));
			facts.audio_rate = parameters->sample_rate;
			facts.audio_channels = parameters->ch_layout.nb_channels;
		}
	}

	AVPacket* packet = av_packet_alloc();
	int32_t since_key = 0;

	while (av_read_frame(format, packet) >= 0)
	{
		const int32_t index = packet->stream_index;
		const double base = av_q2d(format->streams[index]->time_base);
		const double end = ((double)packet->pts + (double)packet->duration) * base;

		if (index == video_index)
		{
			facts.video_packets += 1;
			if (end > facts.video_seconds)
			{
				facts.video_seconds = end;
			}
			if ((packet->flags & AV_PKT_FLAG_KEY) != 0)
			{
				facts.key_frames += 1;
				since_key = 0;
			}
			since_key += 1;
			if (since_key > facts.longest_key_run)
			{
				facts.longest_key_run = since_key;
			}
		}
		else if (index == audio_index)
		{
			facts.audio_packets += 1;
			if (end > facts.audio_seconds)
			{
				facts.audio_seconds = end;
			}
		}

		av_packet_unref(packet);
	}

	av_packet_free(&packet);
	avformat_close_input(&format);
	return facts;
}

// One channel of a pixel of a decoded picture, blue first.
static int32_t channel_at(const df_image* picture, int32_t x, int32_t y, int32_t which)
{
	return (int32_t)picture->pixels.pixels[(ptrdiff_t)y * picture->pixels.stride + (ptrdiff_t)x * 4 + which];
}

// Whether a pixel is the colour that was drawn, within what an encoder and a 4:2:0 conversion leave of it.
static bool is_colour(const df_image* picture, int32_t x, int32_t y, int32_t red, int32_t green, int32_t blue)
{
	enum
	{
		TOLERANCE = 24
	};
	return abs(channel_at(picture, x, y, 2) - red) <= TOLERANCE &&
	       abs(channel_at(picture, x, y, 1) - green) <= TOLERANCE &&
	       abs(channel_at(picture, x, y, 0) - blue) <= TOLERANCE;
}

// The UI thread, for a recording that asks it for frames: what is queued is run until `done`, or for `seconds`.
static void pump_ui_finished(double seconds, const df_screen_recording* recording)
{
	const uint64_t deadline = df_now_ms() + (uint64_t)(seconds * 1000.0);
	while (!df_screen_recording_is_finished(recording) && df_now_ms() < deadline)
	{
		(void)df_async_drain(64);
		pf_pump(5);
	}
	(void)df_async_drain(64);
}

static void pump_ui_elapsed(double seconds, const df_screen_recording* recording, double min_elapsed)
{
	const uint64_t deadline = df_now_ms() + (uint64_t)(seconds * 1000.0);
	while (df_screen_recording_elapsed(recording) <= min_elapsed && df_now_ms() < deadline)
	{
		(void)df_async_drain(64);
		pf_pump(5);
	}
	(void)df_async_drain(64);
}

// The mean of one channel over a block, to read a small thing drawn small through an encoder.
static double mean_channel(const df_image* picture, ld_rect block, int32_t which)
{
	double total = 0.0;
	for (int32_t y = block.top; y < block.bottom; ++y)
	{
		for (int32_t x = block.left; x < block.right; ++x)
		{
			total += (double)channel_at(picture, x, y, which);
		}
	}
	return total / (double)((block.right - block.left) * (block.bottom - block.top));
}

// Linux has a writer where the system has none to ask, and a request that names no bitrate is written at the size
// Movie mixer would have asked for, which is what the Windows writer is given for the same movie.
static void should_offer_movie_writing_on_linux(dd_test* t)
{
	df_expect_bool_eq(t, true, df_can_write_movies(), "Render is offered", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_av_can_write_movies(), "by FFmpeg's own encoders", __FILE__, __LINE__);
	df_expect_bool_eq(t, df_can_write_movies(), df_can_write_movies(), "and the answer is the same twice", __FILE__,
	                  __LINE__);

	df_expect_i32_eq(t, 6220800, df_av_default_movie_bitrate((ld_size){1920, 1080}, 30),
	                 "HD at 30 is the 6.2 Mbit/s Movie mixer gives it", __FILE__, __LINE__);
	df_expect_i32_eq(t, 1000000, df_av_default_movie_bitrate((ld_size){64, 64}, 30),
	                 "a tiny movie has Movie mixer's floor", __FILE__, __LINE__);
	df_expect_i32_eq(t, 60000000, df_av_default_movie_bitrate((ld_size){7680, 4320}, 60),
	                 "a huge one its ceiling", __FILE__, __LINE__);
}

// What the Windows writer is held to: a movie with no size or no rate is refused, and what is refused leaves no file
// where the movie should be, which a render would otherwise report as written.
static void should_refuse_an_impossible_movie_on_linux(dd_test* t)
{
	struct
	{
		uint8_t nbuf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	movie_spec spec = default_movie_spec();
	spec.extent = (ld_size){0, 0};
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = df_test_temps_next_path(df_cs(".mp4"), dd_slice_of(path_buf, sizeof path_buf));
	df_movie_writer_request req = request_for(&spec, path);
	df_movie_writer* w = df_create_movie_writer(&req);
	df_expect_bool_eq(t, true, w == NULL, "a zero-sized movie is refused", __FILE__, __LINE__);
	if (w != NULL)
	{
		df_movie_writer_destroy(w);
	}
	df_expect_bool_eq(t, false, path_exists_now(path), "and no partial file is left behind", __FILE__, __LINE__);

	spec.extent = (ld_size){320, 180};
	spec.frame_rate = 0;
	req = request_for(&spec, path);
	w = df_create_movie_writer(&req);
	df_expect_bool_eq(t, true, w == NULL, "a movie with no frame rate is", __FILE__, __LINE__);
	if (w != NULL)
	{
		df_movie_writer_destroy(w);
	}
	df_expect_bool_eq(t, false, path_exists_now(path), "and still leaves nothing behind", __FILE__, __LINE__);

	uint8_t fbuf[DF_PATH_CAP];
	uint8_t mbuf[DF_PATH_CAP];
	const dd_string base = df_test_temps_next_folder(df_cs("no-such-folder"), dd_slice_of(fbuf, sizeof fbuf));
	const dd_string missing = combine_path(base, df_cs("missing"), dd_slice_of(mbuf, sizeof mbuf));
	const dd_string nowhere = combine_path(missing, df_cs("movie.mp4"),
	                                       dd_slice_of(storage->nbuf, sizeof storage->nbuf));
	spec.frame_rate = 30;
	req = request_for(&spec, nowhere);
	w = df_create_movie_writer(&req);
	df_expect_bool_eq(t, true, w == NULL, "so is a folder that is not there", __FILE__, __LINE__);
	if (w != NULL)
	{
		df_movie_writer_destroy(w);
	}
	dd_free(t->alloc, storage, sizeof *storage);
}

// A movie written with picture and sound is AV1 and AAC in an MP4 that opens, plays and means what was drawn: its
// size, its length, its colours, its sound, and an index at the front.
static void should_write_a_movie_of_av1_and_aac(dd_test* t)
{
	const movie_spec spec = default_movie_spec();
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = df_test_temps_next_path(df_cs(".mp4"), dd_slice_of(path_buf, sizeof path_buf));
	const df_movie_writer_request req = request_for(&spec, path);
	df_movie_writer* writer = df_create_movie_writer(&req);
	if (!df_expect_bool_eq(t, true, writer != NULL, "a writer is made", __FILE__, __LINE__))
	{
		return;
	}

	df_expect_bool_eq(t, true, write_movie(writer, &spec), "frames and sound are accepted", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_movie_writer_close(writer), "the movie is finished", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, path_exists_now(path), "and is where it was asked to be", __FILE__, __LINE__);
	uint8_t err_buf[DF_LINE_CAP];
	df_expect_bool_eq(t, true, df_movie_writer_last_error(writer, dd_slice_of(err_buf, sizeof err_buf)).len == 0,
	                  "with no error to report", __FILE__, __LINE__);
	df_movie_writer_destroy(writer);

	const movie_facts facts = read_movie_facts(path);
	df_expect_bool_eq(t, true, facts.opened, "the file opens", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("av1"), dd_string_cstr(facts.video_codec), "the picture is AV1", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("aac"), dd_string_cstr(facts.audio_codec), "the sound is AAC", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, facts.extent.width == spec.extent.width && facts.extent.height == spec.extent.height,
	                  "at the size drawn", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)AV_PIX_FMT_YUV420P, facts.pixel_format, "in 8-bit 4:2:0", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)AVCOL_PRI_BT709, facts.color_primaries, "tagged BT.709", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)AVCOL_TRC_BT709, facts.color_transfer, "with its transfer", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)AVCOL_SPC_BT709, facts.color_space, "and its matrix", __FILE__, __LINE__);
	df_expect_i32_eq(t, (int32_t)AVCOL_RANGE_MPEG, facts.color_range, "in limited range", __FILE__, __LINE__);
	df_expect_i32_eq(t, spec.frames, facts.video_packets, "every frame is one packet of picture", __FILE__, __LINE__);
	df_expect_near(t, 3.0, facts.video_seconds, 0.05, "the picture lasts as long as its frames", __FILE__, __LINE__);
	df_expect_near(t, 3.0, facts.audio_seconds, 0.1, "and the sound as long as its samples", __FILE__, __LINE__);
	df_expect_i32_eq(t, TEST_RATE, facts.audio_rate, "the sound is at the rate asked", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, facts.audio_channels, "in stereo", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, facts.key_frames >= 2, "a key frame comes round again", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, facts.longest_key_run <= 2 * spec.frame_rate, "within two seconds", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_av_index_first(path),
	                  "and the index is before the media, so it plays as it downloads", __FILE__, __LINE__);

	// What the application reads it as.
	df_av_format_decoder* decoder = df_av_format_decoder_create();
	if (!df_expect_bool_eq(t, true, decoder != NULL, "decoder created", __FILE__, __LINE__))
	{
		return;
	}
	df_expect_bool_eq(t, true, df_av_format_decoder_open_path(decoder, path, DF_MEDIA_INTENT_PLAYBACK),
	                  "the application opens the movie", __FILE__, __LINE__);
	df_av_format_decoder_init_streams(decoder, -1, -1, false, false, false);
	df_av_media_info info;
	df_av_media_info_init(&info);
	df_av_format_decoder_info(decoder, &info);
	df_expect_bool_eq(t, true, info.has_video && info.has_audio, "it has picture and sound", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("av1"), info.video_codec, "AV1 to the application", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("aac"), info.audio_codec, "and AAC", __FILE__, __LINE__);
	df_expect_bool_eq(
		t, true, info.display_dimensions.width == spec.extent.width && info.display_dimensions.height == spec.extent.height,
		"the size it was made at", __FILE__, __LINE__);
	df_expect_near(t, 3.0, info.end - info.start, 0.1, "and the length", __FILE__, __LINE__);
	df_expect_near(t, 30.0, info.video_frame_rate, 0.5, "at the rate", __FILE__, __LINE__);
	df_av_media_info_free(&info);

	// The first frame is the one drawn: the colours came through the conversion and the tag.
	df_image* first = NULL;
	df_expect_bool_eq(
		t, true, df_av_format_decoder_extract_frame_at(decoder, &first, spec.extent, 0.0, 0.0, &df_test_cancel, df_test_cancel_gen),
		"the first frame is decoded", __FILE__, __LINE__);
	if (first != NULL)
	{
		const int32_t w = spec.extent.width;
		const int32_t h = spec.extent.height;
		df_expect_bool_eq(t, true, is_colour(first, w / 4, h / 4, 255, 0, 0), "red where it was red", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, true, is_colour(first, w * 3 / 4, h / 4, 0, 255, 0), "green where it was green", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, true, is_colour(first, w / 4, h * 3 / 4 - 8, 0, 0, 255), "blue where it was blue",
		                  __FILE__, __LINE__);
		df_expect_bool_eq(t, true, is_colour(first, w * 3 / 4, h * 3 / 4 - 8, 255, 255, 255),
		                  "and white where it was white", __FILE__, __LINE__);
		df_image_release(first);

		// The sound is the tone: 440 Hz at 10000, not silence.
		df_array pcm;
		df_array_init(&pcm, sizeof(int16_t));
		df_av_format_decoder_extract_audio_pcm(decoder, TEST_RATE, 1.0, &df_test_cancel, df_test_cancel_gen, &pcm);
		int32_t peak = 0;
		for (size_t i = 0; i < pcm.count; ++i)
		{
			const int32_t sample = abs((int32_t)(*(const int16_t*)df_array_at(&pcm, i)));
			if (sample > peak)
			{
				peak = sample;
			}
		}
		df_array_free(&pcm);
		df_expect_bool_eq(t, true, peak > 8000 && peak < 12000, "the tone is heard at the level it was written",
		                  __FILE__, __LINE__);
	}

	df_av_format_decoder_destroy(decoder);
}

// A writer that is let go without being finished, or asked to give up, leaves nothing at the path: not a partial
// movie, and not a movie that looks finished. One that was finished keeps its file whatever is done to it after.
static void should_leave_no_file_of_an_abandoned_movie(dd_test* t)
{
	const movie_spec spec = default_movie_spec();
	movie_spec short_spec = spec;
	short_spec.frames = 10;

	uint8_t path_buf[DF_PATH_CAP];
	dd_string path = df_test_temps_next_path(df_cs(".mp4"), dd_slice_of(path_buf, sizeof path_buf));

	{
		const df_movie_writer_request req = request_for(&spec, path);
		df_movie_writer* writer = df_create_movie_writer(&req);
		df_expect_bool_eq(t, true, writer != NULL && write_movie(writer, &short_spec), "a few frames are written",
		                  __FILE__, __LINE__);
		df_expect_bool_eq(t, true, path_exists_now(path), "and a partial file is the writer's", __FILE__, __LINE__);
		if (writer != NULL)
		{
			df_movie_writer_abandon(writer);
			df_expect_bool_eq(t, false, path_exists_now(path), "abandoned, it is removed", __FILE__, __LINE__);
			df_movie_writer_abandon(writer);
			df_image* f0 = make_test_frame(spec.extent, 0, 0);
			df_expect_bool_eq(t, false, df_movie_writer_write_frame(writer, f0, 0.0),
			                  "and nothing more is written", __FILE__, __LINE__);
			df_image_release(f0);
			df_expect_bool_eq(t, false, df_movie_writer_close(writer), "nor finished", __FILE__, __LINE__);
			df_movie_writer_destroy(writer);
		}
	}

	df_expect_bool_eq(t, false, path_exists_now(path), "nothing is left once it is gone", __FILE__, __LINE__);

	path = df_test_temps_next_path(df_cs(".mp4"), dd_slice_of(path_buf, sizeof path_buf));

	{
		const df_movie_writer_request req = request_for(&spec, path);
		df_movie_writer* writer = df_create_movie_writer(&req);
		df_expect_bool_eq(t, true, writer != NULL && write_movie(writer, &short_spec), "frames are written again",
		                  __FILE__, __LINE__);
		df_expect_bool_eq(t, true, path_exists_now(path), "to a partial file", __FILE__, __LINE__);
		if (writer != NULL)
		{
			df_movie_writer_destroy(writer);
		}
	}

	df_expect_bool_eq(t, false, path_exists_now(path), "which the writer removes when it is let go unfinished",
	                  __FILE__, __LINE__);

	path = df_test_temps_next_path(df_cs(".mp4"), dd_slice_of(path_buf, sizeof path_buf));

	{
		const df_movie_writer_request req = request_for(&spec, path);
		df_movie_writer* writer = df_create_movie_writer(&req);
		df_expect_bool_eq(t, true, writer != NULL && write_movie(writer, &short_spec), "a movie is written", __FILE__,
		                  __LINE__);
		if (writer != NULL)
		{
			df_expect_bool_eq(t, true, df_movie_writer_close(writer), "and finished", __FILE__, __LINE__);
			df_movie_writer_abandon(writer);
			df_movie_writer_destroy(writer);
		}
	}

	df_expect_bool_eq(t, true, path_exists_now(path),
	                  "a finished movie is the caller's, whatever the writer does after", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, read_movie_facts(path).opened, "and plays", __FILE__, __LINE__);
}

// The times a caller gives are kept. A frame later than the next shows what came before it until then, as the
// Windows writer's sink does, so the movie is as long as its times and its sound stays in step; a frame that is not
// after the last is refused, and says why.
static void should_hold_a_picture_through_a_hole_in_the_times(dd_test* t)
{
	movie_spec spec = default_movie_spec();
	spec.with_audio = true;
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = df_test_temps_next_path(df_cs(".mp4"), dd_slice_of(path_buf, sizeof path_buf));
	const df_movie_writer_request req = request_for(&spec, path);
	df_movie_writer* writer = df_create_movie_writer(&req);
	if (!df_expect_bool_eq(t, true, writer != NULL, "a writer is made", __FILE__, __LINE__))
	{
		return;
	}

	df_image* f0 = make_test_frame(spec.extent, 0, 0);
	df_image* f1 = make_test_frame(spec.extent, 1, 0);
	df_image* f2 = make_test_frame(spec.extent, 2, 0);
	df_image* f3 = make_test_frame(spec.extent, 3, 0);

	df_expect_bool_eq(t, true, df_movie_writer_write_frame(writer, f0, 0.0), "the first frame", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_movie_writer_write_frame(writer, f1, 1.0 / 30.0), "the next", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_movie_writer_write_frame(writer, f2, 5.0 / 30.0), "one three frames after it",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_movie_writer_write_frame(writer, f3, 5.0 / 30.0),
	                  "one at the same time is refused", __FILE__, __LINE__);
	uint8_t err_buf[DF_LINE_CAP];
	df_expect_bool_eq(t, false, df_movie_writer_last_error(writer, dd_slice_of(err_buf, sizeof err_buf)).len == 0,
	                  "and the writer says why", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_movie_writer_write_frame(writer, f3, 2.0 / 30.0), "so is one before it",
	                  __FILE__, __LINE__);

	df_image_release(f0);
	df_image_release(f1);
	df_image_release(f2);
	df_image_release(f3);

	// Sound for the first tenth of a second, then a pause, then sound again from half a second in.
	df_array first_pcm;
	(void)make_tone(0, TEST_RATE / 10, &first_pcm);
	df_expect_bool_eq(
		t, true,
		df_movie_writer_write_audio(writer, (dd_view_i16){(const int16_t*)first_pcm.p, first_pcm.count}, 0.0),
		"sound is accepted", __FILE__, __LINE__);
	df_array_free(&first_pcm);

	df_array later_pcm;
	(void)make_tone(TEST_RATE / 2, TEST_RATE / 10, &later_pcm);
	df_expect_bool_eq(
		t, true,
		df_movie_writer_write_audio(writer, (dd_view_i16){(const int16_t*)later_pcm.p, later_pcm.count}, 0.5),
		"and sound after a pause", __FILE__, __LINE__);
	df_array_free(&later_pcm);

	df_expect_bool_eq(t, true, df_movie_writer_close(writer), "the movie is finished", __FILE__, __LINE__);
	df_movie_writer_destroy(writer);

	const movie_facts facts = read_movie_facts(path);
	df_expect_i32_eq(t, 6, facts.video_packets, "the hole is six frames, not three", __FILE__, __LINE__);
	df_expect_near(t, 6.0 / 30.0, facts.video_seconds, 0.01, "so the picture lasts to the last frame", __FILE__,
	               __LINE__);
	df_expect_near(t, 0.6, facts.audio_seconds, 0.05,
	               "and the sound to the end of what it was given, the pause kept", __FILE__, __LINE__);
}

static void cancel_on_progress(void* ctx, double fraction)
{
	(void)fraction;
	(void)df_cancel_begin((df_cancel*)ctx);
}

// Cancel abandons the writer: a render stopped part way leaves neither the movie nor the file it was staged in.
static void should_leave_no_file_of_a_cancelled_render(dd_test* t)
{
	uint8_t folder_buf[DF_PATH_CAP];
	uint8_t movie_buf[DF_PATH_CAP];
	const dd_string folder = df_test_temps_next_folder(df_cs("cancelled-render"), dd_slice_of(folder_buf, sizeof folder_buf));

	df_movie_clip clip = df_make_movie_text(df_cs("Cancelled"), 2.0);
	df_movie_render_request request = {0};
	request.clips = (df_movie_clip_view){&clip, 1};
	request.output = df_derive_movie_output(request.clips, DF_MOVIE_KIND_MOVIE);
	request.kind = DF_MOVIE_KIND_MOVIE;
	request.path = df_intern(combine_path(folder, df_cs("movie.mp4"), dd_slice_of(movie_buf, sizeof movie_buf)));

	df_cancel stop = {0};
	const uint32_t gen = df_cancel_current(&stop);
	df_movie_render_control control;
	df_movie_render_control_init(&control);

	const df_movie_render_result result =
		df_render_movie_to_file(&request, cancel_on_progress, &stop, &stop, gen, &control);

	df_expect_bool_eq(t, true, result.cancelled && !result.ok, "the render says it was cancelled", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, path_exists_now(request.path), "no movie is left", __FILE__, __LINE__);

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 4096);
	dd_pack pack = {dd_slice_u8_make(NULL, 0), df_alloc(), 0, 0, false};
	const dd_block* listing = NULL;
	(void)sys_listing_list(folder, true, &scratch, &pack, &listing, NULL);
	size_t entry_count = 0;
	(void)sys_listing_entries(listing, &entry_count);
	df_expect_size_eq(t, 0, entry_count, "nor the file it was staged in", __FILE__, __LINE__);
	dd_block_free(listing, df_alloc());
	dd_arena_free(&scratch);
}

static ld_point test_client_origin(void* ctx)
{
	(void)ctx;
	return (ld_point){10, 20};
}

typedef struct test_capture_state
{
	int32_t captures;
	ld_size extent;
} test_capture_state;

static const df_image* test_capture_frame(void* ctx)
{
	test_capture_state* st = (test_capture_state*)ctx;
	const df_image* frame = make_test_frame(st->extent, st->captures, 0x30);
	st->captures += 1;
	return frame;
}

static const df_image* test_capture_empty(void* ctx)
{
	(void)ctx;
	return NULL;
}

// What a platform that films a window's own pixels is asked: a frame at a steady rate, from the UI thread. Here the
// test is the UI thread, running what the recorder queues for it, and the window is made of frames drawn here, 321 by
// 201 so that the movie has to be even.
static void should_record_a_window_at_a_steady_rate(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = df_test_temps_next_path(df_cs(".mp4"), dd_slice_of(path_buf, sizeof path_buf));

	df_screen_recording_request request = {0};
	request.path = path;
	request.seconds = 1.0;
	request.draw_pointer = false;
	// The window's client area starts at (10, 20) on the screen, so a script's point there is (100, 100) in it.
	request.client_origin = test_client_origin;

	test_capture_state cap = {0, {321, 201}};
	df_screen_recording* recording = df_start_window_recording(&request, test_capture_frame, &cap);
	if (!df_expect_bool_eq(t, true, recording != NULL, "a recording starts", __FILE__, __LINE__))
	{
		return;
	}

	df_screen_recording_pointer(recording, true, (ld_point){110, 120}, 0.0);
	df_screen_recording_mark(recording, df_cs("first"));

	pump_ui_finished(30.0, recording);

	df_expect_bool_eq(t, true, df_screen_recording_is_finished(recording),
	                  "it finishes by itself once its length is written", __FILE__, __LINE__);
	df_screen_recording_stop(recording);
	pf_pump(0);

	uint8_t sum_buf[DF_LINE_CAP];
	const dd_string summary = df_screen_recording_summary(recording, dd_slice_of(sum_buf, sizeof sum_buf));
	char msg[DF_LINE_CAP + 64];
	(void)snprintf(msg, sizeof msg, "and says it recorded: %.*s", (int)summary.len, (const char*)summary.p);
	df_expect_bool_eq(t, true, txt_str_starts(summary, df_cs("Recorded")), msg, __FILE__, __LINE__);
	df_expect_bool_eq(t, true, cap.captures >= 5, "the window was asked for as the clock went", __FILE__, __LINE__);
	df_screen_recording_destroy(recording);

	const movie_facts facts = read_movie_facts(path);
	df_expect_bool_eq(t, true, facts.opened, "the movie opens", __FILE__, __LINE__);
	df_expect_text_ieq(t, df_cs("av1"), dd_string_cstr(facts.video_codec), "AV1", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, facts.extent.width == 320 && facts.extent.height == 200, "of the window's even size",
	                  __FILE__, __LINE__);
	df_expect_i32_eq(t, 30, facts.video_packets, "a second at 30 frames a second is 30 frames", __FILE__, __LINE__);
	df_expect_near(t, 1.0, facts.video_seconds, 0.05, "which last a second", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, facts.audio_packets, "with no sound", __FILE__, __LINE__);

	// The markers are the moments named, and the movie's end.
	uint8_t markers_path_buf[DF_PATH_CAP];
	const dd_string markers_path =
		df_screen_recording_markers_path(path, dd_slice_of(markers_path_buf, sizeof markers_path_buf));
	df_array markers_bytes;
	df_array_init(&markers_bytes, sizeof(uint8_t));
	(void)df_test_read_file(markers_path, &markers_bytes);
	const dd_string markers = dd_string_make(markers_bytes.p, markers_bytes.count);
	df_expect_bool_eq(t, true, txt_contains(markers, df_cs("\tfirst\n")), "the markers name the moment marked",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, txt_str_ends(markers, df_cs("1.000\tend\n")), "and the end of the movie", __FILE__,
	                  __LINE__);
	df_array_free(&markers_bytes);

	// The pointer the script showed is in the frames: a white arrow at its point, over the window's grey.
	df_av_format_decoder* decoder = df_av_format_decoder_create();
	if (!df_expect_bool_eq(t, true, decoder != NULL, "decoder created", __FILE__, __LINE__))
	{
		return;
	}
	df_expect_bool_eq(t, true, df_av_format_decoder_open_path(decoder, path, DF_MEDIA_INTENT_PLAYBACK),
	                  "the application opens the recording", __FILE__, __LINE__);
	df_av_format_decoder_init_streams(decoder, -1, -1, false, false, false);
	df_image* middle = NULL;
	df_expect_bool_eq(
		t, true,
		df_av_format_decoder_extract_frame_at(decoder, &middle, (ld_size){320, 200}, 0.5, 0.0, &df_test_cancel,
	                                          df_test_cancel_gen),
		"a frame from the middle decodes", __FILE__, __LINE__);
	if (middle != NULL)
	{
		const double arrow = mean_channel(middle, (ld_rect){101, 103, 103, 107}, 1);
		const double beyond = mean_channel(middle, (ld_rect){200, 103, 202, 107}, 1);
		df_expect_bool_eq(t, true, arrow > beyond + 40.0, "the arrow is white where the script pointed", __FILE__,
		                  __LINE__);
		df_image_release(middle);
	}
	df_av_format_decoder_destroy(decoder);
}

// A recording ends when it is told to, from the thread the window's own work is done on: the recorder is waiting on that
// thread for a frame when it is told, so stopping must not wait for the frame the thread is no longer there to give.
static void should_stop_a_recording_that_waits_for_the_ui_thread(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = df_test_temps_next_path(df_cs(".mp4"), dd_slice_of(path_buf, sizeof path_buf));

	df_screen_recording_request request = {0};
	request.path = path;
	request.draw_pointer = false;

	test_capture_state cap = {0, {160, 120}};
	df_screen_recording* recording = df_start_window_recording(&request, test_capture_frame, &cap);
	if (!df_expect_bool_eq(t, true, recording != NULL, "a recording with no length starts", __FILE__, __LINE__))
	{
		return;
	}

	pump_ui_elapsed(0.6, recording, 0.5);
	df_expect_bool_eq(t, false, df_screen_recording_is_finished(recording), "it goes on until it is stopped", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_screen_recording_elapsed(recording) > 0.2, "and its clock runs", __FILE__, __LINE__);

	// The next frame the recorder asks for is never given: this thread is in stop.
	const uint64_t stopped_at = df_now_ms();
	df_screen_recording_stop(recording);
	df_expect_bool_eq(t, true, (df_now_ms() - stopped_at) < 5000,
	                  "stopping does not wait on the thread that stops it", __FILE__, __LINE__);
	df_screen_recording_stop(recording);
	df_expect_bool_eq(t, true, df_screen_recording_is_finished(recording), "it has finished", __FILE__, __LINE__);

	uint8_t sum_buf[DF_LINE_CAP];
	const dd_string summary = df_screen_recording_summary(recording, dd_slice_of(sum_buf, sizeof sum_buf));
	char msg[DF_LINE_CAP + 64];
	(void)snprintf(msg, sizeof msg, "with what it recorded: %.*s", (int)summary.len, (const char*)summary.p);
	df_expect_bool_eq(t, true, txt_str_starts(summary, df_cs("Recorded")), msg, __FILE__, __LINE__);
	df_screen_recording_destroy(recording);

	const movie_facts facts = read_movie_facts(path);
	df_expect_bool_eq(t, true, facts.video_packets >= 10, "the second half of a second was written", __FILE__,
	                  __LINE__);
	uint8_t markers_path_buf[DF_PATH_CAP];
	const dd_string markers_path =
		df_screen_recording_markers_path(path, dd_slice_of(markers_path_buf, sizeof markers_path_buf));
	df_expect_bool_eq(t, true, path_exists_now(markers_path), "and its markers are beside it", __FILE__, __LINE__);
	pf_pump(0);
}

// A window that gives no pixels is no window to record: the recording says so, and writes no movie.
static void should_report_a_recording_of_a_window_with_no_pixels(dd_test* t)
{
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = df_test_temps_next_path(df_cs(".mp4"), dd_slice_of(path_buf, sizeof path_buf));

	df_screen_recording_request request = {0};
	request.path = path;
	df_screen_recording* recording = df_start_window_recording(&request, test_capture_empty, NULL);
	if (!df_expect_bool_eq(t, true, recording != NULL, "a recording starts", __FILE__, __LINE__))
	{
		return;
	}

	pump_ui_finished(30.0, recording);
	df_screen_recording_stop(recording);

	uint8_t sum_buf[DF_LINE_CAP];
	const dd_string summary = df_screen_recording_summary(recording, dd_slice_of(sum_buf, sizeof sum_buf));
	char msg[DF_LINE_CAP + 64];
	(void)snprintf(msg, sizeof msg, "it says it failed: %.*s", (int)summary.len, (const char*)summary.p);
	df_expect_bool_eq(t, true, txt_str_starts(summary, df_cs("Recording failed")), msg, __FILE__, __LINE__);
	df_expect_bool_eq(t, false, path_exists_now(path), "and no movie is written", __FILE__, __LINE__);
	df_screen_recording_destroy(recording);
}

// The INI settings store's own saves, through libdesktop's Linux test seams.

static void should_commit_linux_ini_file_settings_after_durable_save(dd_test* t)
{
	uint8_t folder_buf[DF_PATH_CAP];
	uint8_t path_buf[DF_PATH_CAP];
	uint8_t tmp_buf[DF_PATH_CAP];
	const dd_string settings_folder =
		df_test_temps_next_folder(df_cs("linux-ini-settings"), dd_slice_of(folder_buf, sizeof folder_buf));
	const dd_string settings_path =
		combine_path(settings_folder, df_cs("diffractor.ini"), dd_slice_of(path_buf, sizeof path_buf));
	const dd_string stage_path =
		combine_path(settings_folder, df_cs(".diffractor.ini.tmp"), dd_slice_of(tmp_buf, sizeof tmp_buf));

	const sys_settings_config cfg = {.max_entries = 64, .max_bytes = 4096, .alloc = df_alloc()};
	const size_t sz = sys_settings_size(&cfg);
	uint8_t* block = (uint8_t*)dd_alloc(df_alloc(), sz);
	sys_settings* settings = NULL;
	if (!DD_EXPECT_OK(t, sys_settings_open_ini(dd_slice_of(block, sz), &cfg, settings_path, &settings, NULL)))
	{
		dd_free(df_alloc(), block, sz);
		return;
	}

	df_expect_bool_eq(t, true, sys_settings_set_text(settings, df_cs("test_section"), df_cs("string_value"), df_cs("original")),
	                  "initial write", __FILE__, __LINE__);

	const sys_atomic_test_failure failures[] = {
		SYS_ATOMIC_TEST_OPEN,
		SYS_ATOMIC_TEST_WRITE,
		SYS_ATOMIC_TEST_COMMIT,
	};

	for (size_t i = 0; i < sizeof failures / sizeof failures[0]; ++i)
	{
		// A failed save stays pending, so change the value to exercise each write failure.
		const dd_string pending = i % 2 == 0 ? df_cs("updated") : df_cs("another");
		sys_test_set_atomic_file_failure(failures[i]);
		df_expect_bool_eq(
			t, false, sys_settings_set_text(settings, df_cs("test_section"), df_cs("string_value"), pending),
			"failed write reports false", __FILE__, __LINE__);
		sys_test_set_atomic_file_failure(SYS_ATOMIC_TEST_NONE);

		uint8_t val_buf[DF_LINE_CAP];
		dd_string same_instance = df_string_empty();
		df_expect_bool_eq(
			t, true,
			sys_settings_get_text(settings, df_cs("test_section"), df_cs("string_value"),
		                          dd_slice_of(val_buf, sizeof val_buf), &same_instance, NULL) == DD_OK,
			"same instance reads the pending value", __FILE__, __LINE__);
		df_expect_text_ieq(t, pending, same_instance, "failed write keeps the change in memory",
		                   __FILE__, __LINE__);
		df_expect_bool_eq(t, false, path_exists_now(stage_path), "failed write removes stage", __FILE__, __LINE__);

		uint8_t* re_block = (uint8_t*)dd_alloc(df_alloc(), sz);
		sys_settings* reopened = NULL;
		if (DD_EXPECT_OK(t, sys_settings_open_ini(dd_slice_of(re_block, sz), &cfg, settings_path, &reopened, NULL)))
		{
			dd_string reopened_value = df_string_empty();
			df_expect_bool_eq(
				t, true,
				sys_settings_get_text(reopened, df_cs("test_section"), df_cs("string_value"),
			                          dd_slice_of(val_buf, sizeof val_buf), &reopened_value, NULL) == DD_OK,
				"reopened settings read committed value", __FILE__, __LINE__);
			df_expect_text_ieq(t, df_cs("original"), reopened_value, "failed write preserves on-disk value", __FILE__,
			                   __LINE__);
		}
		dd_free(df_alloc(), re_block, sz);
		df_expect_bool_eq(t, true, path_exists_now(settings_path), "settings file remains present", __FILE__, __LINE__);
	}

	df_expect_bool_eq(t, true, sys_settings_set_text(settings, df_cs("test_section"), df_cs("other_key"), df_cs("next")),
	                  "the next write saves pending changes too", __FILE__, __LINE__);

	uint8_t* re_block = (uint8_t*)dd_alloc(df_alloc(), sz);
	sys_settings* reopened = NULL;
	if (DD_EXPECT_OK(t, sys_settings_open_ini(dd_slice_of(re_block, sz), &cfg, settings_path, &reopened, NULL)))
	{
		uint8_t val_buf[DF_LINE_CAP];
		dd_string reopened_value = df_string_empty();
		df_expect_bool_eq(
			t, true,
			sys_settings_get_text(reopened, df_cs("test_section"), df_cs("string_value"),
		                          dd_slice_of(val_buf, sizeof val_buf), &reopened_value, NULL) == DD_OK,
			"reopened updated value", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("updated"), reopened_value, "successful write reaches disk", __FILE__, __LINE__);
	}
	dd_free(df_alloc(), re_block, sz);

	dd_free(df_alloc(), block, sz);
}

static void should_skip_unchanged_linux_ini_file_settings(dd_test* t)
{
	uint8_t folder_buf[DF_PATH_CAP];
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string settings_folder =
		df_test_temps_next_folder(df_cs("linux-ini-unchanged"), dd_slice_of(folder_buf, sizeof folder_buf));
	(void)sys_dir_create(settings_folder, NULL);
	const dd_string settings_path =
		combine_path(settings_folder, df_cs("diffractor.ini"), dd_slice_of(path_buf, sizeof path_buf));

	const sys_settings_config cfg = {.max_entries = 64, .max_bytes = 4096, .alloc = df_alloc()};
	const size_t sz = sys_settings_size(&cfg);
	uint8_t* block = (uint8_t*)dd_alloc(df_alloc(), sz);
	sys_settings* settings = NULL;
	if (!DD_EXPECT_OK(t, sys_settings_open_ini(dd_slice_of(block, sz), &cfg, settings_path, &settings, NULL)))
	{
		dd_free(df_alloc(), block, sz);
		return;
	}

	df_expect_bool_eq(t, true, sys_settings_set_text(settings, df_cs("test_section"), df_cs("string_value"), df_cs("same")),
	                  "initial write", __FILE__, __LINE__);
	sys_path_state before = {0};
	(void)sys_path_state_get(settings_path, &before, NULL);
	df_expect_bool_eq(t, true, before.presence == SYS_PRESENCE_FOUND, "initial write creates file", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, sys_settings_set_text(settings, df_cs("test_section"), df_cs("string_value"), df_cs("same")),
	                  "unchanged write succeeds", __FILE__, __LINE__);
	sys_path_state after = {0};
	(void)sys_path_state_get(settings_path, &after, NULL);
	df_expect_u64_eq(t, before.index, after.index, "unchanged write does not restage and replace", __FILE__, __LINE__);

	dd_free(df_alloc(), block, sz);
}

static void should_commit_linux_ini_file_settings_from_owned_stage(dd_test* t)
{
	uint8_t folder_buf[DF_PATH_CAP];
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string settings_folder =
		df_test_temps_next_folder(df_cs("linux-ini-owned-stage"), dd_slice_of(folder_buf, sizeof folder_buf));
	(void)sys_dir_create(settings_folder, NULL);
	const dd_string settings_path =
		combine_path(settings_folder, df_cs("diffractor.ini"), dd_slice_of(path_buf, sizeof path_buf));

	const sys_settings_config cfg = {.max_entries = 64, .max_bytes = 4096, .alloc = df_alloc()};
	const size_t sz = sys_settings_size(&cfg);
	uint8_t* b1 = (uint8_t*)dd_alloc(df_alloc(), sz);
	uint8_t* b2 = (uint8_t*)dd_alloc(df_alloc(), sz);
	sys_settings* first = NULL;
	sys_settings* second = NULL;
	if (!DD_EXPECT_OK(t, sys_settings_open_ini(dd_slice_of(b1, sz), &cfg, settings_path, &first, NULL)) ||
	    !DD_EXPECT_OK(t, sys_settings_open_ini(dd_slice_of(b2, sz), &cfg, settings_path, &second, NULL)))
	{
		dd_free(df_alloc(), b1, sz);
		dd_free(df_alloc(), b2, sz);
		return;
	}

	df_expect_bool_eq(t, true, sys_settings_set_text(first, df_cs("test_section"), df_cs("string_value"), df_cs("original")),
	                  "initial write", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, sys_settings_set_text(second, df_cs("test_section"), df_cs("string_value"), df_cs("second")),
	                  "second instance write", __FILE__, __LINE__);
	const bool first_write = sys_settings_set_text(first, df_cs("test_section"), df_cs("string_value"), df_cs("first"));

	df_expect_bool_eq(t, true, first_write, "outer write succeeds with its own stage", __FILE__, __LINE__);

	uint8_t* b3 = (uint8_t*)dd_alloc(df_alloc(), sz);
	sys_settings* reopened = NULL;
	if (DD_EXPECT_OK(t, sys_settings_open_ini(dd_slice_of(b3, sz), &cfg, settings_path, &reopened, NULL)))
	{
		uint8_t val_buf[DF_LINE_CAP];
		dd_string value = df_string_empty();
		df_expect_bool_eq(
			t, true,
			sys_settings_get_text(reopened, df_cs("test_section"), df_cs("string_value"),
		                          dd_slice_of(val_buf, sizeof val_buf), &value, NULL) == DD_OK,
			"reopened setting", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("first"), value, "outer complete write wins with complete bytes", __FILE__,
		                   __LINE__);
	}
	dd_free(df_alloc(), b3, sz);

	dd_free(df_alloc(), b2, sz);
	dd_free(df_alloc(), b1, sz);
}

// File operations as Linux makes them, some through libdesktop's Linux test seams.

static void should_report_linux_file_operation_errors(dd_test* t)
{
	df_file_op_result failure = {0};
	failure.code = DF_FILE_OP_FAILED;
	df_text_copy(dd_slice_of((uint8_t*)failure.error_message, sizeof failure.error_message), df_cs("I/O error"));

	df_expect_bool_eq(t, true, df_file_op_result_failed(&failure), "a failed result reports failed", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, df_file_op_result_success(&failure), "a failed result is not success", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, dd_string_cstr(failure.error_message).len == 0,
	                  "a failure carries a diagnostic", __FILE__, __LINE__);
}

static void should_reject_linux_folder_file_collisions(dd_test* t)
{
	struct
	{
		uint8_t file_buf[DF_PATH_CAP];
		uint8_t missing_buf[DF_PATH_CAP];
		char link_c[DF_PATH_CAP];
		char missing_c[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t root_buf[DF_PATH_CAP];
	uint8_t link_buf[DF_PATH_CAP];
	uint8_t dir_buf[DF_PATH_CAP];
	const dd_string root =
		df_test_temps_next_folder(df_cs("linux-folder-collision"), dd_slice_of(root_buf, sizeof root_buf));
	const dd_string file = combine_path(root, df_cs("occupied"),
	                                    dd_slice_of(storage->file_buf, sizeof storage->file_buf));
	df_test_write_file(file, dd_view_u8_make((const uint8_t*)"not a directory", 15));

	df_expect_bool_eq(t, true, sys_dir_create(file, NULL) != DD_OK, "an existing file is not a successful mkdir",
	                  __FILE__, __LINE__);
	df_array read_bytes;
	df_array_init(&read_bytes, sizeof(uint8_t));
	(void)df_test_read_file(file, &read_bytes);
	df_expect_text_ieq(t, df_cs("not a directory"), dd_string_make(read_bytes.p, read_bytes.count),
	                   "the colliding file is unchanged", __FILE__, __LINE__);
	df_array_free(&read_bytes);

	const dd_string link = combine_path(root, df_cs("dangling"), dd_slice_of(link_buf, sizeof link_buf));
	const dd_string missing = combine_path(root, df_cs("missing"),
	                                       dd_slice_of(storage->missing_buf, sizeof storage->missing_buf));
	df_text_copy(dd_slice_of((uint8_t*)storage->missing_c, sizeof storage->missing_c), missing);
	df_text_copy(dd_slice_of((uint8_t*)storage->link_c, sizeof storage->link_c), link);
	df_expect_bool_eq(t, true, symlink(storage->missing_c, storage->link_c) == 0, "the dangling symlink is made",
	                  __FILE__, __LINE__);

	df_expect_bool_eq(t, true, sys_dir_create(link, NULL) != DD_OK, "a dangling symlink is not a directory", __FILE__,
	                  __LINE__);
	const dd_string dir = combine_path(root, df_cs("directory"), dd_slice_of(dir_buf, sizeof dir_buf));
	df_expect_bool_eq(t, true, sys_dir_create(dir, NULL) == DD_OK, "a new directory is created", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, sys_dir_create(dir, NULL) == DD_EXISTS, "a colliding mkdir reports exists", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, sys_dir_create_chain(dir, NULL) == DD_OK, "an existing directory is accepted", __FILE__,
	                  __LINE__);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_preserve_linux_directory_move_on_unsupported_no_replace(dd_test* t)
{
	struct
	{
		uint8_t orig_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t root_buf[DF_PATH_CAP];
	uint8_t src_buf[DF_PATH_CAP];
	uint8_t dst_buf[DF_PATH_CAP];
	const dd_string root =
		df_test_temps_next_folder(df_cs("linux-directory-move"), dd_slice_of(root_buf, sizeof root_buf));
	const dd_string source = combine_path(root, df_cs("source"), dd_slice_of(src_buf, sizeof src_buf));
	const dd_string destination = combine_path(root, df_cs("destination"), dd_slice_of(dst_buf, sizeof dst_buf));
	df_expect_bool_eq(t, true, sys_dir_create(source, NULL) == DD_OK, "source directory exists", __FILE__, __LINE__);
	const dd_string orig = combine_path(source, df_cs("original.txt"),
	                                    dd_slice_of(storage->orig_buf, sizeof storage->orig_buf));
	df_test_write_file(orig, dd_view_u8_make((const uint8_t*)"original", 8));

	(void)sys_dir_create(destination, NULL);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 4096);
	sys_transfer_result out = {0};
	const sys_transfer_options opts = {false, false, false, NULL, NULL};
	const dd_status st = sys_move_item(source, destination, &opts, &scratch, &out, NULL);
	dd_arena_free(&scratch);

	df_expect_bool_eq(t, true, st != DD_OK, "no-replace directory move over existing destination fails", __FILE__,
	                  __LINE__);
	df_array read_bytes;
	df_array_init(&read_bytes, sizeof(uint8_t));
	(void)df_test_read_file(orig, &read_bytes);
	df_expect_text_ieq(t, df_cs("original"), dd_string_make(read_bytes.p, read_bytes.count), "source is retained",
	                   __FILE__, __LINE__);
	df_array_free(&read_bytes);
	df_expect_bool_eq(t, true, path_exists_now(destination), "existing destination is preserved", __FILE__, __LINE__);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_refuse_linux_copy_identity_overwrites(dd_test* t)
{
	struct
	{
		char src_c[DF_PATH_CAP];
		char alias_c[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t root_buf[DF_PATH_CAP];
	uint8_t src_buf[DF_PATH_CAP];
	uint8_t alias_buf[DF_PATH_CAP];
	const dd_string root =
		df_test_temps_next_folder(df_cs("linux-copy-identity"), dd_slice_of(root_buf, sizeof root_buf));
	const dd_string source = combine_path(root, df_cs("source.bin"), dd_slice_of(src_buf, sizeof src_buf));
	const dd_string alias = combine_path(root, df_cs("alias.bin"), dd_slice_of(alias_buf, sizeof alias_buf));
	const uint8_t bytes_data[] = {1, 2, 3, 4};
	const dd_view_u8 bytes = dd_view_u8_make(bytes_data, sizeof bytes_data);
	df_test_write_file(source, bytes);

	df_text_copy(dd_slice_of((uint8_t*)storage->src_c, sizeof storage->src_c), source);
	df_text_copy(dd_slice_of((uint8_t*)storage->alias_c, sizeof storage->alias_c), alias);
	df_expect_bool_eq(t, true, link(storage->src_c, storage->alias_c) == 0, "the hard link is made", __FILE__, __LINE__);

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 4096);
	sys_transfer_result out = {0};
	const dd_status same_path = sys_copy_file(source, source, NULL, &scratch, &out, NULL);
	df_expect_bool_eq(t, true, same_path != DD_OK, "copy to self fails", __FILE__, __LINE__);

	df_array got;
	df_array_init(&got, sizeof(uint8_t));
	(void)df_test_read_file(source, &got);
	df_expect_bool_eq(t, true, dd_view_u8_eq(df_array_bytes(&got), bytes), "copy to self preserves source", __FILE__,
	                  __LINE__);
	df_array_free(&got);

	const dd_status hard_link = sys_copy_file(source, alias, NULL, &scratch, &out, NULL);
	df_expect_bool_eq(t, true, hard_link != DD_OK, "copy to hard-link alias fails", __FILE__, __LINE__);

	df_array_init(&got, sizeof(uint8_t));
	(void)df_test_read_file(source, &got);
	df_expect_bool_eq(t, true, dd_view_u8_eq(df_array_bytes(&got), bytes), "hard-link source bytes survive", __FILE__,
	                  __LINE__);
	df_array_free(&got);

	df_array_init(&got, sizeof(uint8_t));
	(void)df_test_read_file(alias, &got);
	df_expect_bool_eq(t, true, dd_view_u8_eq(df_array_bytes(&got), bytes), "hard-link destination bytes survive",
	                  __FILE__, __LINE__);
	df_array_free(&got);

	dd_arena_free(&scratch);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_report_linux_copy_flush_failures(dd_test* t)
{
	struct
	{
		uint8_t ro_dir_buf[DF_PATH_CAP];
		uint8_t dst_buf[DF_PATH_CAP];
		uint8_t partial_buf[DF_PATH_CAP];
		char ro_dir_c[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t root_buf[DF_PATH_CAP];
	uint8_t src_buf[DF_PATH_CAP];
	const dd_string root = df_test_temps_next_folder(df_cs("linux-copy-flush"), dd_slice_of(root_buf, sizeof root_buf));
	(void)sys_dir_create(root, NULL);
	const dd_string ro_dir = combine_path(root, df_cs("ro"),
	                                      dd_slice_of(storage->ro_dir_buf, sizeof storage->ro_dir_buf));
	(void)sys_dir_create(ro_dir, NULL);
	const dd_string source = combine_path(root, df_cs("source.bin"), dd_slice_of(src_buf, sizeof src_buf));
	const dd_string destination = combine_path(ro_dir, df_cs("destination.bin"),
	                                           dd_slice_of(storage->dst_buf, sizeof storage->dst_buf));
	const dd_string partial_path = combine_path(root, df_cs("partial.bin"),
	                                            dd_slice_of(storage->partial_buf, sizeof storage->partial_buf));
	const uint8_t src_data[] = {9, 8, 7, 6, 5, 4};
	const uint8_t orig_data[] = {1, 2, 3};
	const dd_view_u8 source_bytes = dd_view_u8_make(src_data, sizeof src_data);
	const dd_view_u8 original_destination = dd_view_u8_make(orig_data, sizeof orig_data);
	df_test_write_file(source, source_bytes);
	df_test_write_file(destination, original_destination);

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 4096);
	sys_transfer_result out = {0};

	const sys_transfer_options copy_opts = {true, false, false, NULL, NULL};
	const dd_status partial_result = sys_copy_file(source, partial_path, &copy_opts, &scratch, &out, NULL);
	df_expect_bool_eq(t, true, partial_result == DD_OK, "copy completes", __FILE__, __LINE__);

	df_array got;
	df_array_init(&got, sizeof(uint8_t));
	(void)df_test_read_file(partial_path, &got);
	df_expect_bool_eq(t, true, dd_view_u8_eq(df_array_bytes(&got), source_bytes), "copy has every byte", __FILE__,
	                  __LINE__);
	df_array_free(&got);

	df_text_copy(dd_slice_of((uint8_t*)storage->ro_dir_c, sizeof storage->ro_dir_c), ro_dir);
	(void)chmod(storage->ro_dir_c, S_IRUSR | S_IXUSR);
	const dd_status write_result = sys_copy_file(source, destination, NULL, &scratch, &out, NULL);
	(void)chmod(storage->ro_dir_c, S_IRWXU);
	df_expect_bool_eq(t, true, write_result != DD_OK, "write failure to read-only destination is reported", __FILE__,
	                  __LINE__);

	df_array_init(&got, sizeof(uint8_t));
	(void)df_test_read_file(destination, &got);
	df_expect_bool_eq(t, true, dd_view_u8_eq(df_array_bytes(&got), original_destination),
	                  "write failure preserves prior destination", __FILE__, __LINE__);
	df_array_free(&got);

	dd_arena_free(&scratch);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void move_or_copy_for_test(df_move_or_copy_result* out, dd_view_string files, dd_view_string folders,
                                  dd_string target, bool is_move, bool replace_existing)
{
	*out = df_move_or_copy(files, folders, target, is_move, replace_existing);
}

static void should_claim_linux_auto_rename_destinations_atomically(dd_test* t)
{
	struct
	{
		uint8_t src_file_buf[DF_PATH_CAP];
		uint8_t tgt_file_buf[DF_PATH_CAP];
		uint8_t rep_src_buf[DF_PATH_CAP];
		uint8_t rep_tgt_buf[DF_PATH_CAP];
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t src_dir_buf[DF_PATH_CAP];
		uint8_t tgt_dir_buf[DF_PATH_CAP];
		df_move_or_copy_result result;
		df_move_or_copy_result replace;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const dd_string root =
		df_test_temps_next_folder(df_cs("linux-auto-rename"), dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string source_folder =
		combine_path(root, df_cs("source"), dd_slice_of(storage->src_dir_buf, sizeof storage->src_dir_buf));
	const dd_string target =
		combine_path(root, df_cs("target"), dd_slice_of(storage->tgt_dir_buf, sizeof storage->tgt_dir_buf));
	(void)sys_dir_create(source_folder, NULL);
	(void)sys_dir_create(target, NULL);

	const dd_string source = combine_path(source_folder, df_cs("photo.txt"),
	                                      dd_slice_of(storage->src_file_buf, sizeof storage->src_file_buf));
	const dd_string target_photo = combine_path(target, df_cs("photo.txt"),
	                                            dd_slice_of(storage->tgt_file_buf, sizeof storage->tgt_file_buf));
	const uint8_t src_data[] = {7};
	const uint8_t comp_data[] = {3};
	const dd_view_u8 source_bytes = dd_view_u8_make(src_data, sizeof src_data);
	const dd_view_u8 competing_bytes = dd_view_u8_make(comp_data, sizeof comp_data);
	df_test_write_file(source, source_bytes);
	df_test_write_file(target_photo, competing_bytes);

	move_or_copy_for_test(&storage->result, (dd_view_string){&source, 1}, (dd_view_string){NULL, 0}, target, false,
	                      false);

	df_expect_bool_eq(t, true, df_file_op_result_success(&storage->result.op),
	                  "copy retries after a raced file candidate", __FILE__, __LINE__);
	df_expect_size_eq(t, 1, storage->result.created_files.count, "one copied file is reported", __FILE__, __LINE__);
	if (storage->result.created_files.count == 1)
	{
		const dd_string created = *(const dd_string*)df_array_at(&storage->result.created_files, 0);
		df_expect_bool_eq(t, false, dd_string_eq(created, target_photo),
		                  "the raced name was not reported as copied", __FILE__, __LINE__);

		df_array got;
		df_array_init(&got, sizeof(uint8_t));
		(void)df_test_read_file(target_photo, &got);
		df_expect_bool_eq(t, true, dd_view_u8_eq(df_array_bytes(&got), competing_bytes), "competing file bytes survive",
		                  __FILE__, __LINE__);
		df_array_free(&got);

		df_array_init(&got, sizeof(uint8_t));
		(void)df_test_read_file(created, &got);
		df_expect_bool_eq(t, true, dd_view_u8_eq(df_array_bytes(&got), source_bytes), "reported file has source bytes",
		                  __FILE__, __LINE__);
		df_array_free(&got);
	}
	df_move_or_copy_result_free(&storage->result);

	const dd_string replace_source = combine_path(source_folder, df_cs("replace.txt"),
	                                              dd_slice_of(storage->rep_src_buf, sizeof storage->rep_src_buf));
	const dd_string replace_target = combine_path(target, df_cs("replace.txt"),
	                                              dd_slice_of(storage->rep_tgt_buf, sizeof storage->rep_tgt_buf));
	df_test_write_file(replace_source, source_bytes);
	df_test_write_file(replace_target, competing_bytes);
	move_or_copy_for_test(&storage->replace, (dd_view_string){&replace_source, 1}, (dd_view_string){NULL, 0}, target,
	                      false, true);
	df_expect_bool_eq(t, true, df_file_op_result_success(&storage->replace.op), "explicit replace still succeeds",
	                  __FILE__, __LINE__);

	df_array got;
	df_array_init(&got, sizeof(uint8_t));
	(void)df_test_read_file(replace_target, &got);
	df_expect_bool_eq(t, true, dd_view_u8_eq(df_array_bytes(&got), source_bytes), "replace writes source bytes",
	                  __FILE__, __LINE__);
	df_array_free(&got);
	df_move_or_copy_result_free(&storage->replace);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_reject_linux_recursive_copy_into_descendant(dd_test* t)
{
	struct
	{
		uint8_t photo_buf[DF_PATH_CAP];
		uint8_t child_src_buf[DF_PATH_CAP];
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t child_buf[DF_PATH_CAP];
		df_move_or_copy_result result;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("linux-descendant-copy"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string source =
		combine_path(root, df_cs("source"), dd_slice_of(storage->src_buf, sizeof storage->src_buf));
	const dd_string child =
		combine_path(source, df_cs("child"), dd_slice_of(storage->child_buf, sizeof storage->child_buf));
	(void)sys_dir_create_chain(child, NULL);
	const dd_string photo = combine_path(source, df_cs("photo.txt"),
	                                     dd_slice_of(storage->photo_buf, sizeof storage->photo_buf));
	const uint8_t b = 1;
	df_test_write_file(photo, dd_view_u8_make(&b, 1));

	move_or_copy_for_test(&storage->result, (dd_view_string){NULL, 0}, (dd_view_string){&source, 1}, child, false,
	                      false);
	df_expect_bool_eq(t, true, df_file_op_result_failed(&storage->result.op), "copy into descendant fails", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false,
	                  path_exists_now(combine_path(child, df_cs("source"),
	                                               dd_slice_of(storage->child_src_buf, sizeof storage->child_src_buf))),
	                  "descendant target is not created", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, path_exists_now(photo), "source remains available", __FILE__, __LINE__);
	df_move_or_copy_result_free(&storage->result);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_delete_linux_directory_symlinks(dd_test* t)
{
	struct
	{
		uint8_t link_buf[DF_PATH_CAP];
		uint8_t f2_buf[DF_PATH_CAP];
		char target_c[DF_PATH_CAP];
		char link_c[DF_PATH_CAP];
		uint8_t root_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t src_buf[DF_PATH_CAP];
	uint8_t tgt_buf[DF_PATH_CAP];
	uint8_t f1_buf[DF_PATH_CAP];
	const dd_string root = df_test_temps_next_folder(df_cs("linux-delete-symlink"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string source = combine_path(root, df_cs("source"), dd_slice_of(src_buf, sizeof src_buf));
	const dd_string target = combine_path(root, df_cs("target"), dd_slice_of(tgt_buf, sizeof tgt_buf));
	const dd_string link_path = combine_path(source, df_cs("linked"),
	                                         dd_slice_of(storage->link_buf, sizeof storage->link_buf));
	(void)sys_dir_create(source, NULL);
	(void)sys_dir_create(target, NULL);
	const uint8_t b1 = 1;
	const uint8_t b2 = 2;
	df_test_write_file(combine_path(source, df_cs("file.txt"), dd_slice_of(f1_buf, sizeof f1_buf)),
	                   dd_view_u8_make(&b1, 1));
	const dd_string target_file = combine_path(target, df_cs("target.txt"),
	                                           dd_slice_of(storage->f2_buf, sizeof storage->f2_buf));
	df_test_write_file(target_file, dd_view_u8_make(&b2, 1));

	df_text_copy(dd_slice_of((uint8_t*)storage->target_c, sizeof storage->target_c), target);
	df_text_copy(dd_slice_of((uint8_t*)storage->link_c, sizeof storage->link_c), link_path);
	df_expect_bool_eq(t, true, symlink(storage->target_c, storage->link_c) == 0, "the directory symlink is made",
	                  __FILE__, __LINE__);

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 4096);
	sys_transfer_result out = {0};
	dd_error err = {0};
	const dd_status st =
		sys_delete_items((dd_view_string){&source, 1}, SYS_DELETE_PERMANENT, NULL, &scratch, &out, &err);
	dd_arena_free(&scratch);

	char msg[DF_LINE_CAP];
	(void)snprintf(msg, sizeof msg, "delete succeeds (%s)", err.text);
	df_expect_bool_eq(t, true, st == DD_OK, msg, __FILE__, __LINE__);
	df_expect_bool_eq(t, false, path_exists_now(source), "source folder is removed", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, path_exists_now(target_file), "symlink target survives", __FILE__, __LINE__);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_move_or_copy_linux_directory_symlinks(dd_test* t)
{
	struct
	{
		uint8_t lt_buf[DF_PATH_CAP];
		uint8_t src_link_buf[DF_PATH_CAP];
		uint8_t copied_link_buf[DF_PATH_CAP];
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t tgt_buf[DF_PATH_CAP];
		char lt_c[DF_PATH_CAP];
		char sl_c[DF_PATH_CAP];
		char cl_c[DF_PATH_CAP];
		char read_buf[DF_PATH_CAP];
		char msg[DF_MESSAGE_CAP + 32];
		df_move_or_copy_result result;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const dd_string root =
		df_test_temps_next_folder(df_cs("linux-copy-symlink"), dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string source =
		combine_path(root, df_cs("source"), dd_slice_of(storage->src_buf, sizeof storage->src_buf));
	const dd_string target =
		combine_path(root, df_cs("target"), dd_slice_of(storage->tgt_buf, sizeof storage->tgt_buf));
	const dd_string link_target = combine_path(root, df_cs("linked-target"),
	                                           dd_slice_of(storage->lt_buf, sizeof storage->lt_buf));
	(void)sys_dir_create(source, NULL);
	(void)sys_dir_create(target, NULL);
	(void)sys_dir_create(link_target, NULL);

	const dd_string src_link = combine_path(source, df_cs("linked"),
	                                        dd_slice_of(storage->src_link_buf, sizeof storage->src_link_buf));
	df_text_copy(dd_slice_of((uint8_t*)storage->lt_c, sizeof storage->lt_c), link_target);
	df_text_copy(dd_slice_of((uint8_t*)storage->sl_c, sizeof storage->sl_c), src_link);
	df_expect_bool_eq(t, true, symlink(storage->lt_c, storage->sl_c) == 0, "the symlink is made", __FILE__, __LINE__);

	move_or_copy_for_test(&storage->result, (dd_view_string){NULL, 0}, (dd_view_string){&source, 1}, target, false,
	                      false);
	(void)snprintf(storage->msg, sizeof storage->msg, "copy succeeds (%s)", storage->result.op.error_message);
	df_expect_bool_eq(t, true, df_file_op_result_success(&storage->result.op), storage->msg, __FILE__, __LINE__);
	df_expect_size_eq(t, 1, storage->result.created_folders.count, "one folder reported", __FILE__, __LINE__);
	if (storage->result.created_folders.count == 1)
	{
		const dd_string copied_folder = *(const dd_string*)df_array_at(&storage->result.created_folders, 0);
		const dd_string copied_link = combine_path(copied_folder, df_cs("linked"),
		                                           dd_slice_of(storage->copied_link_buf,
		                                                       sizeof storage->copied_link_buf));
		df_text_copy(dd_slice_of((uint8_t*)storage->cl_c, sizeof storage->cl_c), copied_link);
		struct stat lst = {0};
		df_expect_bool_eq(t, true, lstat(storage->cl_c, &lst) == 0 && S_ISLNK(lst.st_mode),
		                  "directory symlink is recreated", __FILE__, __LINE__);
		const ssize_t rlen = readlink(storage->cl_c, storage->read_buf, sizeof storage->read_buf - 1);
		if (rlen >= 0)
		{
			storage->read_buf[rlen] = '\0';
		}
		else
		{
			storage->read_buf[0] = '\0';
		}
		df_expect_text_eq(t, link_target, dd_string_cstr(storage->read_buf), "link target spelling is preserved",
		                  __FILE__, __LINE__);
	}
	df_move_or_copy_result_free(&storage->result);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_move_or_copy_into_its_own_folder_with_auto_rename(dd_test* t)
{
	struct
	{
		uint8_t inside_buf[DF_PATH_CAP];
		uint8_t ci_buf[DF_PATH_CAP];
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t file_buf[DF_PATH_CAP];
		uint8_t folder_buf[DF_PATH_CAP];
		char msg[DF_MESSAGE_CAP + 32];
		df_move_or_copy_result file_result;
		df_move_or_copy_result folder_result;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("linux-copy-self-parent"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string file =
		combine_path(root, df_cs("photo.txt"), dd_slice_of(storage->file_buf, sizeof storage->file_buf));
	const dd_string folder =
		combine_path(root, df_cs("album"), dd_slice_of(storage->folder_buf, sizeof storage->folder_buf));
	const uint8_t b7 = 7;
	const uint8_t b8 = 8;
	df_test_write_file(file, dd_view_u8_make(&b7, 1));
	(void)sys_dir_create(folder, NULL);
	df_test_write_file(combine_path(folder, df_cs("inside.txt"),
	                                dd_slice_of(storage->inside_buf, sizeof storage->inside_buf)),
	                   dd_view_u8_make(&b8, 1));

	move_or_copy_for_test(&storage->file_result, (dd_view_string){&file, 1}, (dd_view_string){NULL, 0}, root, false,
	                      false);
	(void)snprintf(storage->msg, sizeof storage->msg, "file copy succeeds (%s)", storage->file_result.op.error_message);
	df_expect_bool_eq(t, true, df_file_op_result_success(&storage->file_result.op), storage->msg, __FILE__, __LINE__);
	df_expect_size_eq(t, 1, storage->file_result.created_files.count, "one copied file reported", __FILE__, __LINE__);
	if (storage->file_result.created_files.count == 1)
	{
		const dd_string created = *(const dd_string*)df_array_at(&storage->file_result.created_files, 0);
		df_expect_bool_eq(t, false, dd_string_eq(created, file), "copy uses a new file name", __FILE__, __LINE__);
		df_array got;
		df_array_init(&got, sizeof(uint8_t));
		(void)df_test_read_file(created, &got);
		df_expect_bool_eq(t, true, dd_view_u8_eq(df_array_bytes(&got), dd_view_u8_make(&b7, 1)),
		                  "copied file has the source bytes", __FILE__, __LINE__);
		df_array_free(&got);
	}
	df_move_or_copy_result_free(&storage->file_result);

	move_or_copy_for_test(&storage->folder_result, (dd_view_string){NULL, 0}, (dd_view_string){&folder, 1}, root, false,
	                      false);
	(void)snprintf(storage->msg, sizeof storage->msg, "folder copy succeeds (%s)",
	               storage->folder_result.op.error_message);
	df_expect_bool_eq(t, true, df_file_op_result_success(&storage->folder_result.op), storage->msg, __FILE__, __LINE__);
	df_expect_size_eq(t, 1, storage->folder_result.created_folders.count, "one copied folder reported", __FILE__,
	                  __LINE__);
	if (storage->folder_result.created_folders.count == 1)
	{
		const dd_string created_dir = *(const dd_string*)df_array_at(&storage->folder_result.created_folders, 0);
		df_expect_bool_eq(t, false, dd_string_eq(created_dir, folder), "copy uses a new folder name", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, true,
		                  path_exists_now(combine_path(created_dir, df_cs("inside.txt"),
		                                               dd_slice_of(storage->ci_buf, sizeof storage->ci_buf))),
		                  "copied folder has the source contents", __FILE__, __LINE__);
	}
	df_move_or_copy_result_free(&storage->folder_result);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_move_or_copy_stop_on_inner_linux_folder_collision(dd_test* t)
{
	struct
	{
		uint8_t inside_buf[DF_PATH_CAP];
		uint8_t album2_buf[DF_PATH_CAP];
		uint8_t album_inside_buf[DF_PATH_CAP];
		uint8_t tgt_album_buf[DF_PATH_CAP];
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t tgt_buf[DF_PATH_CAP];
		uint8_t album_buf[DF_PATH_CAP];
		df_move_or_copy_result result;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("linux-inner-collision"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string source =
		combine_path(root, df_cs("album"), dd_slice_of(storage->src_buf, sizeof storage->src_buf));
	const dd_string target =
		combine_path(root, df_cs("target"), dd_slice_of(storage->tgt_buf, sizeof storage->tgt_buf));
	(void)sys_dir_create(source, NULL);
	(void)sys_dir_create(target, NULL);
	const uint8_t b5 = 5;
	const uint8_t b6 = 6;
	df_test_write_file(combine_path(source, df_cs("inside.txt"),
	                                dd_slice_of(storage->inside_buf, sizeof storage->inside_buf)),
	                   dd_view_u8_make(&b5, 1));

	const dd_string tgt_album = combine_path(target, df_cs("album"),
	                                         dd_slice_of(storage->tgt_album_buf, sizeof storage->tgt_album_buf));
	df_test_write_file(tgt_album, dd_view_u8_make(&b6, 1));
	move_or_copy_for_test(&storage->result, (dd_view_string){NULL, 0}, (dd_view_string){&source, 1}, target, false,
	                      true);

	df_expect_bool_eq(t, true, df_file_op_result_failed(&storage->result.op), "file/folder collision fails", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false,
	                  path_exists_now(combine_path(target, df_cs("album (2)"),
	                                               dd_slice_of(storage->album2_buf, sizeof storage->album2_buf))),
	                  "collision does not retry the top folder", __FILE__, __LINE__);

	df_array got;
	df_array_init(&got, sizeof(uint8_t));
	(void)df_test_read_file(tgt_album, &got);
	df_expect_bool_eq(t, true, dd_view_u8_eq(df_array_bytes(&got), dd_view_u8_make(&b6, 1)),
	                  "competing file survives", __FILE__, __LINE__);
	df_array_free(&got);
	(void)storage->album_inside_buf;
	df_move_or_copy_result_free(&storage->result);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_move_linux_no_replace_without_renameat_or_links(dd_test* t)
{
	uint8_t root_buf[DF_PATH_CAP];
	uint8_t src_buf[DF_PATH_CAP];
	uint8_t dst_buf[DF_PATH_CAP];
	const dd_string root =
		df_test_temps_next_folder(df_cs("linux-move-fallback"), dd_slice_of(root_buf, sizeof root_buf));
	const dd_string source = combine_path(root, df_cs("source.txt"), dd_slice_of(src_buf, sizeof src_buf));
	const dd_string destination = combine_path(root, df_cs("destination.txt"), dd_slice_of(dst_buf, sizeof dst_buf));
	const uint8_t bytes_data[] = {4, 3, 2};
	const dd_view_u8 bytes = dd_view_u8_make(bytes_data, sizeof bytes_data);
	df_test_write_file(source, bytes);

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 4096);
	sys_transfer_result out = {0};
	dd_error err = {0};
	const sys_transfer_options opts = {true, false, false, NULL, NULL};
	const dd_status st = sys_move_item(source, destination, &opts, &scratch, &out, &err);
	dd_arena_free(&scratch);

	char msg[DF_LINE_CAP];
	(void)snprintf(msg, sizeof msg, "fallback move succeeds (%s)", err.text);
	df_expect_bool_eq(t, true, st == DD_OK, msg, __FILE__, __LINE__);
	df_expect_bool_eq(t, false, path_exists_now(source), "source is removed after the exclusive copy", __FILE__,
	                  __LINE__);

	df_array got;
	df_array_init(&got, sizeof(uint8_t));
	(void)df_test_read_file(destination, &got);
	df_expect_bool_eq(t, true, dd_view_u8_eq(df_array_bytes(&got), bytes), "destination has source bytes", __FILE__,
	                  __LINE__);
	df_array_free(&got);
}

static void should_refuse_or_preserve_linux_replace_permissions(dd_test* t)
{
	struct
	{
		uint8_t priv_buf[DF_PATH_CAP];
		char ro_c[DF_PATH_CAP];
		char priv_c[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t root_buf[DF_PATH_CAP];
	uint8_t src_buf[DF_PATH_CAP];
	uint8_t ro_buf[DF_PATH_CAP];
	const dd_string root =
		df_test_temps_next_folder(df_cs("linux-copy-permissions"), dd_slice_of(root_buf, sizeof root_buf));
	const dd_string source = combine_path(root, df_cs("source.txt"), dd_slice_of(src_buf, sizeof src_buf));
	const dd_string read_only = combine_path(root, df_cs("read-only.txt"), dd_slice_of(ro_buf, sizeof ro_buf));
	const dd_string private_file = combine_path(root, df_cs("private.txt"),
	                                            dd_slice_of(storage->priv_buf, sizeof storage->priv_buf));
	const uint8_t b9 = 9;
	const uint8_t b1 = 1;
	const dd_view_u8 source_bytes = dd_view_u8_make(&b9, 1);
	const dd_view_u8 original_bytes = dd_view_u8_make(&b1, 1);
	df_test_write_file(source, source_bytes);
	df_test_write_file(read_only, original_bytes);
	df_test_write_file(private_file, original_bytes);

	df_text_copy(dd_slice_of((uint8_t*)storage->ro_c, sizeof storage->ro_c), read_only);
	df_text_copy(dd_slice_of((uint8_t*)storage->priv_c, sizeof storage->priv_c), private_file);

	(void)chmod(storage->ro_c, S_IRUSR | S_IRGRP | S_IROTH);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 4096);
	sys_transfer_result out = {0};
	const dd_status refused = sys_copy_file(source, read_only, NULL, &scratch, &out, NULL);
	df_expect_bool_eq(t, true, refused != DD_OK, "read-only destination refuses replace", __FILE__, __LINE__);

	df_array got;
	df_array_init(&got, sizeof(uint8_t));
	(void)df_test_read_file(read_only, &got);
	df_expect_bool_eq(t, true, dd_view_u8_eq(df_array_bytes(&got), original_bytes),
	                  "read-only destination bytes survive", __FILE__, __LINE__);
	df_array_free(&got);

	(void)chmod(storage->priv_c, S_IRUSR | S_IWUSR);
	dd_error err = {0};
	const dd_status replaced = sys_copy_file(source, private_file, NULL, &scratch, &out, &err);
	dd_arena_free(&scratch);

	char msg[DF_LINE_CAP];
	(void)snprintf(msg, sizeof msg, "replace succeeds (%s)", err.text);
	df_expect_bool_eq(t, true, replaced == DD_OK, msg, __FILE__, __LINE__);
	struct stat st = {0};
	const uint32_t mode = stat(storage->priv_c, &st) == 0 ? (uint32_t)(st.st_mode & 07777u) : 0u;
	df_expect_bool_eq(t, true, mode == (uint32_t)(S_IRUSR | S_IWUSR), "replace preserves destination permissions",
	                  __FILE__, __LINE__);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_move_or_copy_reject_linux_destination_alias_inside_source(dd_test* t)
{
	struct
	{
		uint8_t a_buf[DF_PATH_CAP];
		uint8_t b_buf[DF_PATH_CAP];
		uint8_t top_buf[DF_PATH_CAP];
		uint8_t mid_buf[DF_PATH_CAP];
		uint8_t nested_src_buf[DF_PATH_CAP];
		uint8_t root_buf[DF_PATH_CAP];
		uint8_t src_buf[DF_PATH_CAP];
		uint8_t tgt_buf[DF_PATH_CAP];
		char nested_c[DF_PATH_CAP];
		char target_c[DF_PATH_CAP];
		df_move_or_copy_result result;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	const dd_string root = df_test_temps_next_folder(df_cs("linux-copy-alias-descendant"),
	                                                 dd_slice_of(storage->root_buf, sizeof storage->root_buf));
	const dd_string source =
		combine_path(root, df_cs("source"), dd_slice_of(storage->src_buf, sizeof storage->src_buf));
	const dd_string sub_a = combine_path(source, df_cs("a"), dd_slice_of(storage->a_buf, sizeof storage->a_buf));
	const dd_string nested = combine_path(sub_a, df_cs("b"), dd_slice_of(storage->b_buf, sizeof storage->b_buf));
	const dd_string target =
		combine_path(root, df_cs("target-link"), dd_slice_of(storage->tgt_buf, sizeof storage->tgt_buf));
	(void)sys_dir_create_chain(nested, NULL);
	const uint8_t b1 = 1;
	const uint8_t b2 = 2;
	const dd_string top = combine_path(source, df_cs("top.txt"),
	                                   dd_slice_of(storage->top_buf, sizeof storage->top_buf));
	df_test_write_file(top, dd_view_u8_make(&b1, 1));
	df_test_write_file(combine_path(sub_a, df_cs("mid.txt"), dd_slice_of(storage->mid_buf, sizeof storage->mid_buf)),
	                   dd_view_u8_make(&b2, 1));

	df_text_copy(dd_slice_of((uint8_t*)storage->nested_c, sizeof storage->nested_c), nested);
	df_text_copy(dd_slice_of((uint8_t*)storage->target_c, sizeof storage->target_c), target);
	df_expect_bool_eq(t, true, symlink(storage->nested_c, storage->target_c) == 0, "the nested symlink is made",
	                  __FILE__, __LINE__);

	move_or_copy_for_test(&storage->result, (dd_view_string){NULL, 0}, (dd_view_string){&source, 1}, target, false,
	                      false);
	df_expect_bool_eq(t, true, df_file_op_result_failed(&storage->result.op), "alias into source is rejected", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false,
	                  path_exists_now(
						  combine_path(nested, df_cs("source"),
	                                   dd_slice_of(storage->nested_src_buf, sizeof storage->nested_src_buf))),
	                  "copy does not create output inside source", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, path_exists_now(top), "source remains available", __FILE__, __LINE__);
	df_move_or_copy_result_free(&storage->result);
	dd_free(t->alloc, storage, sizeof *storage);
}

static const dd_test_case platform_linux_cases[] = {
	{"Should say Trash where Delete goes to the Trash", should_say_trash_where_delete_goes_to_the_trash},
	{"Should offer no eject where the platform has none", should_offer_no_eject_where_the_platform_has_none},
	{"Should offer no command whose service is a stand-in", should_offer_no_command_whose_service_is_a_stand_in},
	{"Should not export the symbols of its static libraries", should_not_export_the_symbols_of_its_static_libraries},
	{"Should find the drive of a folder by its path", should_find_the_drive_of_a_folder_by_its_path},
	{"Should name a medium once where Import lists it", should_name_a_medium_once_where_import_lists_it},
	{"Should offer movie writing on Linux", should_offer_movie_writing_on_linux},
	{"Should refuse an impossible movie on Linux", should_refuse_an_impossible_movie_on_linux},
	{"Should write a movie of AV1 and AAC", should_write_a_movie_of_av1_and_aac},
	{"Should leave no file of an abandoned movie", should_leave_no_file_of_an_abandoned_movie},
	{"Should hold a picture through a hole in the times", should_hold_a_picture_through_a_hole_in_the_times},
	{"Should leave no file of a cancelled render", should_leave_no_file_of_a_cancelled_render},
	{"Should record a window at a steady rate", should_record_a_window_at_a_steady_rate},
	{"Should stop a recording that waits for the UI thread", should_stop_a_recording_that_waits_for_the_ui_thread},
	{"Should report a recording of a window with no pixels", should_report_a_recording_of_a_window_with_no_pixels},
	// PLAT-010 - Linux INI writes published values before the file was durably replaced.
	{"Should commit Linux INI file settings after durable save",
	 should_commit_linux_ini_file_settings_after_durable_save},
	// G21 review - unchanged settings values should not restage and fsync the whole file.
	{"Should skip unchanged Linux INI file settings", should_skip_unchanged_linux_ini_file_settings},
	// G21 review - each settings save needs its own stage path.
	{"Should commit Linux INI file settings from owned stage", should_commit_linux_ini_file_settings_from_owned_stage},
	// PLAT-007 - Linux replacement copy truncated source/destination aliases before reading.
	{"Should reject Linux folder file collisions", should_reject_linux_folder_file_collisions},
	{"Should report Linux file operation errors", should_report_linux_file_operation_errors},
	{"Should preserve Linux directory move on unsupported no replace",
	 should_preserve_linux_directory_move_on_unsupported_no_replace},
	{"Should refuse Linux copy identity overwrites", should_refuse_linux_copy_identity_overwrites},
	// PLAT-007 - Linux copy ignored short writes and delayed close failures.
	{"Should report Linux copy flush failures", should_report_linux_copy_flush_failures},
	// PLAT-008 - Linux auto-rename used a pre-check then an overwrite-capable copy.
	{"Should move or copy by claiming Linux auto rename destinations atomically",
	 should_claim_linux_auto_rename_destinations_atomically},
	// PLAT-009 - Linux recursive folder copy could copy into its own destination.
	{"Should move or copy reject Linux recursive copy into descendant",
	 should_reject_linux_recursive_copy_into_descendant},
	// G21 review - directory symlinks must be listed so delete can unlink them.
	{"Should delete Linux directory symlinks", should_delete_linux_directory_symlinks},
	// G21 review - folder copy must not silently drop directory symlinks.
	{"Should move or copy Linux directory symlinks", should_move_or_copy_linux_directory_symlinks},
	// G21 review - copying into the source's own parent should auto-rename, not fail on identity.
	{"Should move or copy into its own folder with auto rename",
	 should_move_or_copy_into_its_own_folder_with_auto_rename},
	// G21 review - an inner collision belongs to the claimed tree, not the outer name picker.
	{"Should move or copy stop on inner Linux folder collision",
	 should_move_or_copy_stop_on_inner_linux_folder_collision},
	// G21 review - filesystems without renameat2/link support still need a safe no-replace move.
	{"Should move Linux no replace without renameat or links",
	 should_move_linux_no_replace_without_renameat_or_links},
	// G21 review - replacement copy must respect destination writeability and mode.
	{"Should refuse or preserve Linux replace permissions", should_refuse_or_preserve_linux_replace_permissions},
	// G21 review - containment checks must follow aliases into the source subtree.
	{"Should move or copy reject Linux destination alias inside source",
	 should_move_or_copy_reject_linux_destination_alias_inside_source},
};

const dd_test_suite df_test_platform_linux_suite = {
	"platform_linux",
	platform_linux_cases,
	sizeof platform_linux_cases / sizeof platform_linux_cases[0],
};

#endif
