// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Diffractor's file handling over libfiles: loading, saving and format detection for images and
// media files; the still formats libfiles names from their signatures; scanning stills, audio and video
// onto an item, with the art and the media manager's .nfo kept beside music and films; the JPEG, PNG,
// WebP and PSD codecs held to Diffractor's surfaces, settings and decode budget; and Commodore 64 images, drawn
// and listed onto an item, and SID tunes.

#include "files.h"
#include "files_c64.h"
#include "files_codecs.h"
#include "files_internal.h"

#include "app_perf.h"
#include "app_settings.h"
#include "app_text.h"
#include "av_format.h"
#include "av_subtitle.h"
#include "metadata.h"

#include "libdesktop/draw/atlas.h"
#include "libdesktop/draw/color.h"
#include "libdesktop/draw/list.h"
#include "libdesktop/draw/raster.h"
#include "libdesktop/draw/text.h"
#include "libdesktop/platform/backend.h"
#include "libdesktop/platform/clipboard.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/known.h"
#include "libdesktop/sys/launch.h"
#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/json.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/text/utf.h"

#include "lib64/host/session.h"

#include "libfiles/document.h"
#include "libfiles/icc.h"
#include "libfiles/write.h"

#include <float.h>
#include <math.h>

static sys_mutex g_file_perf_mutex;

static inline void file_perf_add_u64(uint64_t* slot, uint64_t delta)
{
	sys_mutex_lock_exclusive(&g_file_perf_mutex);
	*slot += delta;
	sys_mutex_unlock_exclusive(&g_file_perf_mutex);
}
#include <stdio.h>
#include <string.h>

/* ---- Encoded image (df_encoded_image) ------------------------------------------------------------------------ */

df_encoded_image* df_encoded_image_make(dd_view_u8 data, ld_size dimensions, df_image_format format,
                                        dd_orientation orientation)
{
	size_t total = 0;
	if (!dd_add_size(sizeof(df_encoded_image), data.len, &total))
	{
		return NULL;
	}
	df_encoded_image* img = (df_encoded_image*)df_shared_alloc(total, DF_SHARED_ENCODED_IMAGE, NULL);
	if (img == NULL)
	{
		return NULL;
	}
	img->len = data.len;
	img->dimensions = dimensions;
	img->format = format;
	img->orientation = orientation;
	if (data.len > 0 && data.p != NULL)
	{
		memcpy((uint8_t*)(img + 1), data.p, data.len);
	}
	return img;
}

const df_encoded_image* df_encoded_image_retain(const df_encoded_image* image)
{
	if (image == NULL)
	{
		return NULL;
	}
	LD_CHECK(image->shared.kind == DF_SHARED_ENCODED_IMAGE);
	return (const df_encoded_image*)df_shared_retain(&image->shared);
}

void df_encoded_image_release(const df_encoded_image* image)
{
	if (image == NULL)
	{
		return;
	}
	LD_CHECK(image->shared.kind == DF_SHARED_ENCODED_IMAGE);
	df_shared_release(&image->shared);
}

dd_view_u8 df_encoded_image_data(const df_encoded_image* image)
{
	if (image == NULL || image->len == 0)
	{
		return df_bytes_empty();
	}
	return dd_view_u8_make((const uint8_t*)(image + 1), image->len);
}

dd_string df_image_format_extension(df_image_format f)
{
	switch (f)
	{
	case DF_IMAGE_FORMAT_JPEG: return df_cs("jpg");
	case DF_IMAGE_FORMAT_PNG: return df_cs("png");
	case DF_IMAGE_FORMAT_WEBP: return df_cs("webp");
	case DF_IMAGE_FORMAT_JXL: return df_cs("jxl");
	case DF_IMAGE_FORMAT_AVIF: return df_cs("avif");
	// cppcheck-suppress missingReturn ; LD_CHECK(false) calls the _Noreturn ld_trap
	case DF_IMAGE_FORMAT_UNKNOWN: break;
	}
	LD_CHECK(false);
}

dd_string df_image_format_to_string(df_image_format f)
{
	switch (f)
	{
	case DF_IMAGE_FORMAT_JPEG: return df_cs("JPEG");
	case DF_IMAGE_FORMAT_PNG: return df_cs("PNG");
	case DF_IMAGE_FORMAT_WEBP: return df_cs("WEBP");
	case DF_IMAGE_FORMAT_JXL: return df_cs("JXL");
	case DF_IMAGE_FORMAT_AVIF: return df_cs("AVIF");
	case DF_IMAGE_FORMAT_UNKNOWN: break;
	}
	return df_cs("Unknown");
}

/* ---- File groups --------------------------------------------------------------------------------------------- */

enum
{
	DF_PHOTO_TRAITS = DF_FILE_TRAIT_BITMAP | DF_FILE_TRAIT_CACHE_METADATA | DF_FILE_TRAIT_ZOOM |
	                  DF_FILE_TRAIT_HIDE_OVERLAYS | DF_FILE_TRAIT_THUMBNAIL | DF_FILE_TRAIT_PHOTO_METADATA,
	DF_VIDEO_TRAITS = DF_FILE_TRAIT_AV | DF_FILE_TRAIT_PREVIEW_VIDEO | DF_FILE_TRAIT_CACHE_METADATA |
	                  DF_FILE_TRAIT_HIDE_OVERLAYS | DF_FILE_TRAIT_THUMBNAIL | DF_FILE_TRAIT_VIDEO_METADATA,
	DF_AUDIO_TRAITS = DF_FILE_TRAIT_AV | DF_FILE_TRAIT_VISUALIZE_AUDIO | DF_FILE_TRAIT_CACHE_METADATA |
	                  DF_FILE_TRAIT_MUSIC_METADATA,
	DF_COMMODORE_TRAITS = DF_FILE_TRAIT_COMMODORE | DF_FILE_TRAIT_CACHE_METADATA | DF_FILE_TRAIT_NO_METADATA_GROUPING,
	DF_ARCHIVE_TRAITS = DF_FILE_TRAIT_ARCHIVE | DF_FILE_TRAIT_NO_METADATA_GROUPING
};

const df_file_group df_file_group_folder = {0,
                                            DD_STR("folder"),
                                            DD_STR("folders"),
                                            DF_GROUP_KEY_FOLDER,
                                            0x18A59Cu,
                                            DF_ICON_FOLDER,
                                            DF_FILE_TRAIT_NO_METADATA_GROUPING,
                                            {DD_STR("")},
                                            0};

const df_file_group df_file_group_photo = {1,         DD_STR("photo"), DD_STR("photos"), DF_GROUP_KEY_PHOTO,
                                           0x18A549u, DF_ICON_PHOTO,   DF_PHOTO_TRAITS,  {DD_STR("xmp")},
                                           1};

const df_file_group df_file_group_video = {2,
                                           DD_STR("video"),
                                           DD_STR("videos"),
                                           DF_GROUP_KEY_VIDEO,
                                           0xA55018u,
                                           DF_ICON_VIDEO,
                                           DF_VIDEO_TRAITS,
                                           {DD_STR("srt"), DD_STR("smi"), DD_STR("vtt"), DD_STR("ass"), DD_STR("ssa"),
                                            DD_STR("sub"), DD_STR("idx"), DD_STR("sup"), DD_STR("mpl2"), DD_STR("thm"),
                                            DD_STR("xmp"), DD_STR("nfo")},
                                           12};

const df_file_group df_file_group_audio = {3,         DD_STR("audio"), DD_STR(""),      DF_GROUP_KEY_AUDIO,
                                           0xA5184Bu, DF_ICON_AUDIO,   DF_AUDIO_TRAITS, {DD_STR("")},
                                           0};

const df_file_group df_file_group_archive = {4,         DD_STR("archive"), DD_STR("archives"), DF_GROUP_KEY_ARCHIVE,
                                             0x5588DDu, DF_ICON_ARCHIVE,   DF_ARCHIVE_TRAITS,  {DD_STR("")},
                                             0};

const df_file_group df_file_group_commodore = {5,         DD_STR("commodore"), DD_STR(""),          DF_GROUP_KEY_RETRO,
                                               0xFF8811u, DF_ICON_RETRO,       DF_COMMODORE_TRAITS, {DD_STR("")},
                                               0};

const df_file_group df_file_group_other = {6,
                                           DD_STR("other"),
                                           DD_STR("others"),
                                           DF_GROUP_KEY_OTHER,
                                           0x5E5E5Eu,
                                           DF_ICON_DOCUMENT,
                                           DF_FILE_TRAIT_NO_METADATA_GROUPING,
                                           {DD_STR("")},
                                           0};

const df_file_type df_file_type_folder = {&df_file_group_folder, DD_STR(""),   DD_STR(""), DF_FILE_TRAIT_NONE,
                                          DF_ICON_FOLDER,        {DD_STR("")}, 0,          UINT32_MAX};

const df_file_type df_file_type_other = {&df_file_group_other, DD_STR(""),   DD_STR(""), DF_FILE_TRAIT_NONE,
                                         DF_ICON_DOCUMENT,     {DD_STR("")}, 0,          UINT32_MAX};

dd_string df_file_group_display_name(df_file_group_ref g, bool is_plural, dd_slice_u8 out)
{
	const dd_string src = (is_plural && g->plural_name.len > 0) ? g->plural_name : g->name;
	return df_translate_text(src, df_string_empty(), out);
}

uint32_t df_file_group_text_color(df_file_group_ref g, uint32_t default_text_color)
{
	const draw_color a = draw_color_from_color32(default_text_color);
	const draw_color b = draw_color_from_color32(g->color);
	return draw_color_to_color32(draw_color_lerp(a, b, 0.5f));
}

static df_image* df_render_create_icon_surface(df_icon icon)
{
	if (icon == 0)
	{
		return NULL;
	}

	uint8_t utf8[8];
	const size_t len = txt_utf8_encode((uint32_t)icon, dd_slice_of(utf8, sizeof utf8));
	if (len == 0)
	{
		return NULL;
	}

	const dd_allocator* alloc = df_alloc();
	draw_text_host host = {0};
	if (pf_native_text_host(&host) != DD_OK)
	{
		return NULL;
	}

	draw_text_cache* tc = NULL;
	const draw_text_cache_config tc_cfg = {.fonts = 8,
	                                       .entries = 32,
	                                       .arena_bytes = 32 * 1024,
	                                       .scratch_glyphs = 1024,
	                                       .scratch_lines = 64};
	if (draw_text_cache_create(&host, &tc_cfg, alloc, &tc) != DD_OK)
	{
		pf_native_text_host_free(&host);
		return NULL;
	}

	draw_atlas* atlas = NULL;
	const draw_atlas_config atlas_cfg = {.initial_side = 256,
	                                     .max_side = 512,
	                                     .colour_max_side = 0,
	                                     .max_glyph_side = 256,
	                                     .entries = 256};
	if (draw_atlas_create(&host, &atlas_cfg, alloc, &atlas) != DD_OK)
	{
		draw_text_cache_destroy(tc, alloc);
		pf_native_text_host_free(&host);
		return NULL;
	}

	dd_arena scratch = {0};
	dd_arena_init_growable(&scratch, alloc, 32 * 1024);

	df_image* surface = NULL;
	draw_font font = 0;
	const draw_font_desc desc = {
		.family = df_cs("FluentSystemIcons-Resizable, Segoe Fluent Icons, Segoe UI Symbol"),
		.size = 64.0f,
		.weight = 400,
		.italic = false,
	};

	const draw_text_layout* layout = NULL;
	if (draw_font_make(tc, &desc, &font) == DD_OK &&
	    draw_text_layout_build(tc, &scratch, font, DRAW_TEXT_SINGLE_LINE_CENTRE, dd_string_make(utf8, len), 64, 64,
	                           &layout) == DD_OK &&
	    layout != NULL)
	{
		surface = df_image_create(DD_PIXEL_BGRA8, 64, 64);
		if (surface != NULL)
		{
			draw_list list = {0};
			draw_recorder rec = draw_list_begin(&list, &scratch);
			draw_list_clear(&rec, (ld_rect){0, 0, 64, 64}, draw_color_rgba8(0, 0, 0, 0));
			draw_list_text(&rec, layout, (ld_point){0, 0}, draw_color_rgba8(220, 220, 220, 255),
			               (draw_highlight_view){NULL, 0});
			draw_list_end(&rec);

			draw_atlas_frame_begin(atlas);
			const draw_frame df = {
				.target = surface->pixels,
				.damage = {0, 0, 64, 64},
				.list = &list,
				.atlas = atlas,
			};
			if (draw_raster(&df, &scratch, NULL) != DD_OK)
			{
				df_image_release(surface);
				surface = NULL;
			}
		}
	}

	dd_arena_free(&scratch);
	draw_atlas_destroy(atlas, alloc);
	draw_text_cache_destroy(tc, alloc);
	pf_native_text_host_free(&host);
	return surface;
}

df_image* df_file_type_default_thumbnail(df_file_type_ref ft)
{
	return df_render_create_icon_surface(ft->group->icon);
}

/* ---- Module state -------------------------------------------------------------------------------------------- */

enum
{
	/* Room for every seeded type (files.c's seeds table, 353 today); df_files_init checks it. */
	DF_MAX_FILE_TYPES = 448
};

typedef struct df_group_name_snapshot
{
	df_shared shared;
	df_hash map;      /* nocase hash(name) -> index into df_file_group_ref */
	df_array entries; /* df_file_group_ref */
} df_group_name_snapshot;

typedef struct df_file_op_row
{
	df_file_type_ref ft;
	uint64_t counts[DF_FILE_OP_COUNT];
} df_file_op_row;

typedef struct df_files_module_state
{
	sys_mutex init_lock;
	bool loaded;

	df_file_group_ref groups[DF_FILE_GROUP_MAX_COUNT];
	df_file_type types[DF_MAX_FILE_TYPES];
	df_file_type_ref type_refs[DF_MAX_FILE_TYPES];
	size_t type_count;

	df_hash types_by_name; /* nocase hash(ext) -> index in types */
	df_shared_slot groups_by_name;

	/* Resolved tools, owned on the UI thread after df_apply_tools. */
	df_array installed_tools;                      /* df_file_tool */
	df_array group_tools[DF_FILE_GROUP_MAX_COUNT]; /* const df_file_tool* */
	df_array type_tools[DF_MAX_FILE_TYPES];        /* const df_file_tool* */
	df_array map_links;                            /* df_file_map_link */

	/* File op statistics */
	sys_mutex op_stats_lock;
	df_array op_stats; /* df_file_op_row */

	/* Test hooks */
	size_t jpeg_photoshop_cap;
	char fail_next_webp_chunk[8];
	void (*before_publish_fn)(void* ctx, dd_string destination);
	void* before_publish_ctx;
	void (*before_publish_test_fn)(dd_string path);

	/* Decode budget */
	sys_mutex max_decode_bytes_lock;
	bool max_decode_bytes_set;
	int64_t max_decode_bytes;

	/* Clipboard image lifetime for df_clipboard_image_of */
	const df_image* clipboard_image;

	/* Folder art 60s cache */
	sys_mutex folder_art_lock;
	char cached_art_folder[DF_PATH_CAP];
	bool cached_art_is_audio;
	const df_encoded_image* cached_art;
	uint64_t cached_art_ms;
} df_files_module_state;

static df_files_module_state state;

static void group_name_snapshot_release(df_shared* s)
{
	df_group_name_snapshot* snap = (df_group_name_snapshot*)s;
	df_hash_free(&snap->map);
	df_array_free(&snap->entries);
}

static df_group_name_snapshot* group_name_snapshot_create(void)
{
	/* The published spellings outlive the language change that built them. */
	const dd_allocator* alloc = df_alloc_process();
	df_group_name_snapshot* snap = (df_group_name_snapshot*)df_shared_alloc_in(alloc, sizeof(df_group_name_snapshot),
	                                                                           DF_SHARED_GROUP_NAME_SNAPSHOT,
	                                                                           group_name_snapshot_release);
	if (snap == NULL)
	{
		return NULL;
	}
	df_hash_init(&snap->map);
	df_array_init(&snap->entries, sizeof(df_file_group_ref));
	snap->map.alloc = alloc;
	snap->entries.alloc = alloc;
	return snap;
}

static void snapshot_try_add(df_group_name_snapshot* snap, dd_string name, df_file_group_ref g)
{
	if (name.len == 0)
	{
		return;
	}
	const uint64_t key = df_hash_string_nocase(name);
	if (df_hash_get(&snap->map, key, NULL))
	{
		return;
	}
	const size_t idx = snap->entries.count;
	df_file_group_ref* slot = (df_file_group_ref*)df_array_push(&snap->entries);
	if (slot != NULL)
	{
		*slot = g;
		(void)df_hash_put(&snap->map, key, (uint64_t)idx);
	}
}

/* ---- Tool invocation ----------------------------------------------------------------------------------------- */

typedef struct df_tool_sub_ctx
{
	dd_string path;
	dd_string exe_path;
} df_tool_sub_ctx;

static dd_status tool_substitute(void* ctx_ptr, dd_string token, txt_str_out* out)
{
	const df_tool_sub_ctx* ctx = (const df_tool_sub_ctx*)ctx_ptr;
	dd_string val;
	if (dd_string_eq(token, df_cs("item-path")))
	{
		val = ctx->path;
	}
	else if (dd_string_eq(token, df_cs("exe-path")))
	{
		val = ctx->exe_path;
	}
	else
	{
		return DD_OK;
	}
	char qbuf[DF_PATH_CAP];
	size_t qlen = 0;
	if (txt_str_quote_if_white_space(val, dd_slice_of(qbuf, sizeof qbuf), &qlen) == DD_OK)
	{
		txt_str_out_add(out, dd_string_make((const uint8_t*)qbuf, qlen));
	}
	else
	{
		txt_str_out_add(out, val);
	}
	return DD_OK;
}

bool df_file_tool_invoke(const df_file_tool* tool, dd_string path)
{
	if (tool == NULL || tool->exe_path.len == 0)
	{
		return false;
	}
	df_tool_sub_ctx ctx = {path, tool->exe_path};
	char args_buf[DF_MESSAGE_CAP];
	size_t args_len = 0;
	if (txt_str_replace_tokens(tool->invoke_text, tool_substitute, &ctx, dd_slice_of(args_buf, sizeof args_buf - 1),
	                           &args_len) != DD_OK)
	{
		return false;
	}
	args_buf[args_len] = '\0';
	const dd_string args_str = dd_string_make((const uint8_t*)args_buf, args_len);

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 4096);
	dd_error err = {0};
	/* The tool's text is a command line's tail, which may quote several arguments: split, not passed as one. */
	const dd_status st = sys_launch_command_line(tool->exe_path, args_str, df_string_empty(), &scratch, &err);
	dd_arena_free(&scratch);
	return st == DD_OK;
}

/* ---- Group lookup and registration --------------------------------------------------------------------------- */

df_file_group_ref df_file_group_from_index(int32_t from_id)
{
	df_load_file_types();
	if (from_id < 0 || from_id >= DF_FILE_GROUP_MAX_COUNT)
	{
		return &df_file_group_other;
	}
	return state.groups[from_id];
}

df_file_group_ref df_parse_file_group(dd_string text)
{
	const df_group_name_snapshot* snap = (const df_group_name_snapshot*)df_shared_slot_load(&state.groups_by_name);
	if (snap == NULL)
	{
		return NULL;
	}
	const uint64_t key = df_hash_string_nocase(text);
	uint64_t idx = 0;
	df_file_group_ref found = NULL;
	if (df_hash_get(&snap->map, key, &idx) && (size_t)idx < snap->entries.count)
	{
		found = *(const df_file_group_ref*)df_array_at(&snap->entries, (size_t)idx);
	}
	df_shared_release(&snap->shared);
	return found;
}

void df_register_file_group_spellings(void)
{
	df_group_name_snapshot* snap = group_name_snapshot_create();
	if (snap == NULL)
	{
		return;
	}

	/* Canonical names always win collisions. */
	for (size_t i = 0; i < DF_FILE_GROUP_MAX_COUNT; i++)
	{
		const df_file_group_ref g = state.groups[i];
		if (g != NULL)
		{
			snapshot_try_add(snap, g->name, g);
		}
	}

	char buf[DF_LINE_CAP];
	for (size_t i = 0; i < DF_FILE_GROUP_MAX_COUNT; i++)
	{
		const df_file_group_ref g = state.groups[i];
		if (g == NULL)
		{
			continue;
		}
		snapshot_try_add(snap, g->plural_name, g);
		const dd_string singular = df_file_group_display_name(g, false, dd_slice_of(buf, sizeof buf));
		snapshot_try_add(snap, df_intern(singular), g);
		const dd_string plural = df_file_group_display_name(g, true, dd_slice_of(buf, sizeof buf));
		snapshot_try_add(snap, df_intern(plural), g);
	}

	snapshot_try_add(snap, df_cs("c64"), &df_file_group_commodore);
	df_shared_slot_store(&state.groups_by_name, &snap->shared);
	df_shared_release(&snap->shared);
}

/* ---- Subtitle & sidecar helpers ------------------------------------------------------------------------------ */

bool df_is_subtitle_extension(dd_string ext)
{
	if (ext.len > 0 && ext.p[0] == '.')
	{
		ext = dd_string_make(ext.p + 1, ext.len - 1);
	}
	static const dd_string extensions[] = {DD_STR("srt"), DD_STR("vtt"), DD_STR("ass"), DD_STR("ssa"), DD_STR("smi"),
	                                       DD_STR("sub"), DD_STR("idx"), DD_STR("sup"), DD_STR("mpl2")};
	for (size_t i = 0; i < sizeof extensions / sizeof extensions[0]; i++)
	{
		if (df_text_ieq(ext, extensions[i]))
		{
			return true;
		}
	}
	return false;
}

bool df_is_subtitle_suffix(dd_string word)
{
	static const dd_string flags[] = {DD_STR("forced"), DD_STR("sdh"), DD_STR("cc")};
	for (size_t i = 0; i < sizeof flags / sizeof flags[0]; i++)
	{
		if (df_text_ieq(word, flags[i]))
		{
			return true;
		}
	}
	return df_is_language_word(word);
}

static dd_string path_stem(dd_string path)
{
	const dd_string name = sys_path_file_name(path);
	const dd_string ext = sys_path_extension(path);
	return dd_string_make(name.p, name.len - ext.len);
}

dd_string df_moved_sidecar_path(dd_string primary, dd_string destination, dd_string sidecar, dd_slice_u8 out)
{
	const dd_string stem = path_stem(primary);
	const dd_string name = sys_path_file_name(sidecar);
	const bool after_stem = name.len > stem.len && name.p[stem.len] == '.' &&
	                        df_text_ieq(dd_string_make(name.p, stem.len), stem);
	const dd_string tail = after_stem ? dd_string_make(name.p + stem.len, name.len - stem.len)
	                                  : sys_path_extension(sidecar);
	const dd_string dst_folder = sys_path_folder(destination);
	const dd_string dst_stem = path_stem(destination);

	txt_str_out b = txt_str_out_make(out);
	if (dst_folder.len > 0)
	{
		txt_str_out_add(&b, dst_folder);
		const uint8_t last = dst_folder.p[dst_folder.len - 1];
		if (last != '\\' && last != '/')
		{
			txt_str_out_byte(&b, df_path_separator());
		}
	}
	txt_str_out_add(&b, dst_stem);
	txt_str_out_add(&b, tail);
	return txt_str_out_text(&b);
}

/* ---- File type table ----------------------------------------------------------------------------------------- */

typedef struct df_file_type_seed
{
	df_file_group_ref group;
	const char* extension;
	const char* text;
	df_file_traits traits;
	lf_image_format still_format; /* LF_IMAGE_FORMAT_UNKNOWN for non-still entries */
} df_file_type_seed;

static int32_t cmp_dd_string_nocase(const void* a, const void* b)
{
	const dd_string* sa = (const dd_string*)a;
	const dd_string* sb = (const dd_string*)b;
	return txt_icmp(*sa, *sb);
}

static void add_sidecar_unique(df_file_type* ft, dd_string s)
{
	if (s.len == 0)
	{
		return;
	}
	for (size_t i = 0; i < ft->sidecar_count; i++)
	{
		if (df_text_ieq(ft->sidecars[i], s))
		{
			return;
		}
	}
	if (ft->sidecar_count < DF_FILE_GROUP_MAX_SIDECARS)
	{
		ft->sidecars[ft->sidecar_count++] = s;
	}
}

static void sort_sidecars(df_file_type* ft)
{
	for (size_t i = 1; i < ft->sidecar_count; i++)
	{
		const dd_string key = ft->sidecars[i];
		size_t j = i;
		while (j > 0 && cmp_dd_string_nocase(&ft->sidecars[j - 1], &key) > 0)
		{
			ft->sidecars[j] = ft->sidecars[j - 1];
			j--;
		}
		ft->sidecars[j] = key;
	}
}

static void build_file_types(void)
{
	static const df_file_type_seed seeds[] = {
		{&df_file_group_video, "264", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "265", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "302", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "3fr", "Hasselblad raw", DF_FILE_TRAIT_RAW | DF_FILE_TRAIT_EDIT,
	     LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "669", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "722", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "A64", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "aa", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "aa3", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "aax", "Audible Audiobook", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "aac,adt,adts", "Advanced Audio Coding", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "ac3", "Dolby Digital (AC-3)", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "ac4", "Dolby AC-4", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "acm", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "adf", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "adp", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "ads", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "adx", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "aea", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "afc", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "aif, aifc, aiff", "Audio Interchange File Format", DF_FILE_TRAIT_EMBEDDED_XMP,
	     LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "au,snd", "Sun Microsystems and NeXT audio", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "aix", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "amf", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "amr", "Adaptive Multi-Rate audio", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "ams", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "ape", "Monkey's Audio (APE)", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "apl", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "apng", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "apv", "Advanced Professional Video", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "aptx", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "aptxhd", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "aqt", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "arw,arq,sr2,srf", "Sony raw", DF_FILE_TRAIT_RAW | DF_FILE_TRAIT_EDIT,
	     LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "bay", "Casio raw", DF_FILE_TRAIT_RAW | DF_FILE_TRAIT_EDIT, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "cap", "Phase One raw", DF_FILE_TRAIT_RAW | DF_FILE_TRAIT_EDIT, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "asf", "Windows Media",
	     DF_FILE_TRAIT_EMBEDDED_XMP | DF_FILE_TRAIT_EDIT | DF_FILE_TRAIT_IN_PLACE_METADATA, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "ast", "Audio Stream", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "avi", "Audio Visual Interleave",
	     DF_FILE_TRAIT_EMBEDDED_XMP | DF_FILE_TRAIT_EDIT | DF_FILE_TRAIT_IN_PLACE_METADATA, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "avr", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "avs", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "avs2", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "bcstm", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "bfstm", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{NULL, NULL, NULL, 0, LF_IMAGE_FORMAT_BMP},
		{&df_file_group_video, "bmv", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "brstm", "Binary Revolution Stream", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "caf", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "cavs", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "cdata", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "cdg", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "cif", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "cpk", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "crw,cr2,cr3", "Canon raw", DF_FILE_TRAIT_RAW | DF_FILE_TRAIT_EDIT,
	     LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "cs1,sti,ia", "Sinar raw", DF_FILE_TRAIT_RAW | DF_FILE_TRAIT_EDIT,
	     LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "cdxl", "Commodore CDXL video", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "daud", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "dav", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "dbm", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "cda", "CD Audio Track", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "dc2,dcr,dcs,drf,k25,kc2,kdc", "Kodak raw", DF_FILE_TRAIT_RAW | DF_FILE_TRAIT_EDIT,
	     LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "dff", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "digi", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "divx", "DivX video", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "dmf", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "dng", "Adobe Digital Negative",
	     DF_FILE_TRAIT_RAW | DF_FILE_TRAIT_EDIT | DF_FILE_TRAIT_EMBEDDED_XMP | DF_FILE_TRAIT_IN_PLACE_METADATA,
	     LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "dnxhd", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "dnxhr", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "drc", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "dsf", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "dsm", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "dss", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "dtk", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "dtm", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "dts", "DTS (sound system)", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "dtshd", "DTS (sound system)", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "dv,dif", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "dvd", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "eac3,ec3", "Dolby Digital Plus (E-AC-3)", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "erf", "Epson raw", DF_FILE_TRAIT_RAW | DF_FILE_TRAIT_EDIT, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "mfw", "Mamiya raw", DF_FILE_TRAIT_RAW | DF_FILE_TRAIT_EDIT, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "raw", "Panasonic or Leica raw", DF_FILE_TRAIT_RAW | DF_FILE_TRAIT_EDIT,
	     LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "exr", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "fap", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "far", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "fff", "Hasselblad or Imacon raw", DF_FILE_TRAIT_RAW | DF_FILE_TRAIT_EDIT,
	     LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "fits", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "flac", "Free Lossless Audio", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "flm", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "flv", "Flash video",
	     DF_FILE_TRAIT_EMBEDDED_XMP | DF_FILE_TRAIT_EDIT | DF_FILE_TRAIT_IN_PLACE_METADATA, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "fsb", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "fwse", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "g722", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "g723_1", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "g728", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "g729", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "gdm", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "genh", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{NULL, NULL, NULL, 0, LF_IMAGE_FORMAT_GIF},
		{&df_file_group_video, "gsm", "GSM Full Rate", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "gxf", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "h261", "H.261 video", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "h263", "H.263 video", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "h264", "H.264 / AVC video", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "h265", "H.265 / HEVC video", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "hca", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "hdr", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "hevc", "H.265 / HEVC video", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "evc", "MPEG-5 EVC", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "ice", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "ico", "Microsoft Windows icon", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "id3", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "idf", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "iff", "ILBM", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "ifv", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "iiq", "Phase One raw", DF_FILE_TRAIT_RAW | DF_FILE_TRAIT_EDIT, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "imf", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "ircam", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "ism", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "isma", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "ismv", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "it", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "ivf", "On2 IVF video", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "ivr", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "j2b", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "j2c", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "j2k", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "jif", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "jls", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "jp2", "JPEG 2000", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{NULL, NULL, NULL, 0, LF_IMAGE_FORMAT_JPEG},
		{&df_file_group_photo, "jpx", "JPEG 2000", DF_FILE_TRAIT_EDIT, LF_IMAGE_FORMAT_UNKNOWN},
		{NULL, NULL, NULL, 0, LF_IMAGE_FORMAT_JXL},
		{&df_file_group_video, "jss", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "koa", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "kux", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "latm", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "lbc", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "lbm", "ILBM", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "ljpg", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "loas", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "lrc", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "lrv", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "lvf", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "m15", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "mid,midi,rmi", "Musical Instrument Digital Interface", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "m2p", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "m2t", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "m2ts", "MPEG-2 TS video", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "mac", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "mdc,mrw", "Minolta raw", DF_FILE_TRAIT_RAW | DF_FILE_TRAIT_EDIT,
	     LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "mdl", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "med", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "mef", "Mamiya raw", DF_FILE_TRAIT_RAW | DF_FILE_TRAIT_EDIT, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "mj2", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "mjpeg", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "mjpg", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "mk3d", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "mka", "Matroska audio", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "mks", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "mkv", "Matroska video", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "mlp", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "mmcmp", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "mmf", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "mms", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "mng", "Multiple Network Graphics animation", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "mo3", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "mod", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "mos", "Leaf raw", DF_FILE_TRAIT_RAW | DF_FILE_TRAIT_EDIT, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "mp3", "MPEG Layer 3",
	     DF_FILE_TRAIT_EMBEDDED_XMP | DF_FILE_TRAIT_EDIT | DF_FILE_TRAIT_THUMBNAIL | DF_FILE_TRAIT_IN_PLACE_METADATA,
	     LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "mov", "QuickTime movie",
	     DF_FILE_TRAIT_EMBEDDED_XMP | DF_FILE_TRAIT_EDIT | DF_FILE_TRAIT_IN_PLACE_METADATA, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "mp4,mp4a,mp4v,m4v,m4b,f4v,3g2,3gp2,3gp,3gpp,crm", "MPEG-4",
	     DF_FILE_TRAIT_EMBEDDED_XMP | DF_FILE_TRAIT_EDIT | DF_FILE_TRAIT_IN_PLACE_METADATA, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "crm", "Canon Cinema RAW Light",
	     DF_FILE_TRAIT_EMBEDDED_XMP | DF_FILE_TRAIT_EDIT | DF_FILE_TRAIT_IN_PLACE_METADATA, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "m4a,mp4a,m4r", "MPEG-4 Audio",
	     DF_FILE_TRAIT_EMBEDDED_XMP | DF_FILE_TRAIT_EDIT | DF_FILE_TRAIT_THUMBNAIL | DF_FILE_TRAIT_IN_PLACE_METADATA,
	     LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "m4p", "MPEG-4 (DRM)",
	     DF_FILE_TRAIT_EMBEDDED_XMP | DF_FILE_TRAIT_EDIT | DF_FILE_TRAIT_THUMBNAIL | DF_FILE_TRAIT_IN_PLACE_METADATA,
	     LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "mpc", "Musepack", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "mpd", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "mpeg,mpg,mpe,m1v,m2v,mp2,mpv,m2p,m2t,vob,ms-pvr,dvr-ms", "MPEG", DF_FILE_TRAIT_EDIT,
	     LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "mpa,m2a", "MPEG",
	     DF_FILE_TRAIT_EMBEDDED_XMP | DF_FILE_TRAIT_EDIT | DF_FILE_TRAIT_IN_PLACE_METADATA, LF_IMAGE_FORMAT_UNKNOWN},
		{NULL, NULL, NULL, 0, LF_IMAGE_FORMAT_HEIF},
		{&df_file_group_video, "avc1", "Advanced Video Coding", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "mptm", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "msbc", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "msf", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "mt2", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "mtaf", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "mtm", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "mts", "AVCHD video", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "musx", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "mvi", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "mxf", "SMPTE Material Exchange Format", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "mxg", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "nef,nrw", "Nikon raw", DF_FILE_TRAIT_RAW | DF_FILE_TRAIT_EDIT, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "nist", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "nsp", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "nst", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "nut", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "obu", "AV1 video stream", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "oga", "Ogg audio", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "ogg", "Ogg audio", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "ogm", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "ogv", "Ogg video", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "ogx", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "okt", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "oma", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "omg", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "opus", "Opus audio", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "qoa", "Quite OK Audio", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "iamf", "Immersive Audio Model and Formats", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "lc3", "Low Complexity Communication Codec", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "orf,ori", "Olympus raw", DF_FILE_TRAIT_RAW | DF_FILE_TRAIT_EDIT,
	     LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "paf", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "pam", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "pbm", "Portable bitmap", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "pcd", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "pct", "Apple Macintosh PICT image", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "pcx", "ZSoft's PC Paint image", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "pef,ptx", "Pentax raw", DF_FILE_TRAIT_RAW | DF_FILE_TRAIT_EDIT,
	     LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "pfm", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "pgm", "Portable graymap", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "pgmyuv", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "pic", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "pict", "Apple Macintosh PICT image", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "pjs", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "plm", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{NULL, NULL, NULL, 0, LF_IMAGE_FORMAT_PNG},
		{&df_file_group_photo, "ppm", "Portable Pixmap", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{NULL, NULL, NULL, 0, LF_IMAGE_FORMAT_PSD},
		{&df_file_group_audio, "psm", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "psp", "Sony PSP video", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "pt36", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "ptm", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "pvf", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "pxn", "Logitech raw", DF_FILE_TRAIT_RAW | DF_FILE_TRAIT_EDIT, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "qcif", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "qtk", "Apple Quicktake raw", DF_FILE_TRAIT_RAW | DF_FILE_TRAIT_EDIT,
	     LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "ra, rm", "RealAudio", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "raf", "Fuji raw", DF_FILE_TRAIT_RAW | DF_FILE_TRAIT_EDIT, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "ras", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "rco", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "rcv", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "rmd,r3d", "RED", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "rgb", "Silicon Graphics Image", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "rm", "RealMedia", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "roq", "Quake 3 video", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "rsd", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "rso", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "rt", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "rw2", "Panasonic raw", DF_FILE_TRAIT_RAW | DF_FILE_TRAIT_EDIT, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "rwl", "Leica raw", DF_FILE_TRAIT_RAW | DF_FILE_TRAIT_EDIT, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "s3m", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "sami", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "sbc", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "sbg", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "scc", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "sdr2", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "sds", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "sdx", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "ser", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "sf", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "sfx", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "sfx2", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "sgi", "Silicon Graphics Image", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "shn", "Shorten (SHN)", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "sid", "Commodore 64 SID tune", DF_FILE_TRAIT_SID_TUNE, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "son", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "sox", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "spdif", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "sph", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "spx", "Speex low bitrate audio", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "srw", "Samsung raw", DF_FILE_TRAIT_RAW | DF_FILE_TRAIT_EDIT, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "ss2", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "st26", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "stk", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "stl", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "stm", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "stp", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "str", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "ag", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "swf", "Macromedia Flash", DF_FILE_TRAIT_EMBEDDED_XMP, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "tak", "Tom's Lossless Audio Kompressor", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "tga,targa", "Truevision TGA (Targa) image", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "tco", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "thd", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{NULL, NULL, NULL, 0, LF_IMAGE_FORMAT_TIFF},
		{&df_file_group_photo, "cin", "Kodak Cineon Image", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "dpx", "Digital Picture Exchange", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "tod", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "ts", "MPEG-2 Transport Stream", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "tta", "True Audio", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "ty", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "ty+", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "ult", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "umx", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "v210", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "vag", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "vc1", "SMPTE VC-1 video", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "vc2", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "viv", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "voc", "Creative Labs Soundblaster", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "vpk", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "vqe", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "vqf", "Yamaha TwinVQ", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "vql", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "w64", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "wap", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "wav", "Microsoft Wave",
	     DF_FILE_TRAIT_EMBEDDED_XMP | DF_FILE_TRAIT_EDIT | DF_FILE_TRAIT_IN_PLACE_METADATA, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "wbm", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "wbmp", NULL, DF_FILE_TRAIT_EDIT, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "web", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "webm", "WebM video", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{NULL, NULL, NULL, 0, LF_IMAGE_FORMAT_WEBP},
		{&df_file_group_audio, "wma", "Windows Media Audio 9",
	     DF_FILE_TRAIT_EMBEDDED_XMP | DF_FILE_TRAIT_EDIT | DF_FILE_TRAIT_IN_PLACE_METADATA, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "wmv,wm", "Windows Media video",
	     DF_FILE_TRAIT_EMBEDDED_XMP | DF_FILE_TRAIT_EDIT | DF_FILE_TRAIT_IN_PLACE_METADATA, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "wow", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "wsd", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "wtv", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "wv", "WavPack", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "x3f", "Sigma raw", DF_FILE_TRAIT_RAW | DF_FILE_TRAIT_EDIT, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "xbm", "X Window System Bitmap", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "xl", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "xm", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "xmv", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "xpk", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_photo, "xpm", "X Window System Pixmap", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "xvag", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_audio, "xx", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "y4m", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "yop", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "yuv", "Raw YUV video format", 0, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_video, "yuv10", NULL, 0, LF_IMAGE_FORMAT_UNKNOWN},

		{&df_file_group_archive, "zip", "ZIP archive", DF_FILE_TRAIT_ARCHIVE, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_archive, "rar", "RAR archive", DF_FILE_TRAIT_ARCHIVE, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_archive, "7z", "7-Zip archive", DF_FILE_TRAIT_ARCHIVE, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_archive, "gz", "gzip-compressed tar archive", DF_FILE_TRAIT_ARCHIVE, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_archive, "tgz", "gzip-compressed tar archive", DF_FILE_TRAIT_ARCHIVE, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_archive, "cpio", "cpio archive", DF_FILE_TRAIT_ARCHIVE, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_archive, "iso", "ISO 9660 disc image", DF_FILE_TRAIT_ARCHIVE, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_archive, "cab", "Microsoft Cabinet", DF_FILE_TRAIT_ARCHIVE, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_archive, "pax", "POSIX pax archive", DF_FILE_TRAIT_ARCHIVE, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_archive, "lzip", "lzip-compressed tar archive", DF_FILE_TRAIT_ARCHIVE, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_archive, "lza", NULL, DF_FILE_TRAIT_ARCHIVE, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_archive, "bzip2,bz2", "bzip2-compressed tar archive", DF_FILE_TRAIT_ARCHIVE,
	     LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_archive, "tar", "Tape archive (tar)", DF_FILE_TRAIT_ARCHIVE, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_archive, "lha", "LHA archive", DF_FILE_TRAIT_ARCHIVE, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_archive, "a,ar", "Unix ar archive", DF_FILE_TRAIT_ARCHIVE, LF_IMAGE_FORMAT_UNKNOWN},

		{&df_file_group_commodore, "d64", "Commodore 1541 disk", DF_FILE_TRAIT_DISK_IMAGE | DF_FILE_TRAIT_COMMODORE,
	     LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_commodore, "d71", "Commodore 1571 disk", DF_FILE_TRAIT_DISK_IMAGE | DF_FILE_TRAIT_COMMODORE,
	     LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_commodore, "d81", "Commodore 1581 disk", DF_FILE_TRAIT_DISK_IMAGE | DF_FILE_TRAIT_COMMODORE,
	     LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_commodore, "g64", "Commodore 1541 disk as its tracks",
	     DF_FILE_TRAIT_DISK_IMAGE | DF_FILE_TRAIT_COMMODORE, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_commodore, "lnx", "Commodore 64 Lynx archive",
	     DF_FILE_TRAIT_DISK_IMAGE | DF_FILE_TRAIT_COMMODORE, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_commodore, "tap", "Commodore 64 tape recording", DF_FILE_TRAIT_COMMODORE,
	     LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_commodore, "t64", "Commodore 64 tape archive", DF_FILE_TRAIT_COMMODORE,
	     LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_commodore, "crt", "Commodore 64 cartridge", DF_FILE_TRAIT_COMMODORE, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_commodore, "prg", "Commodore 64 program", DF_FILE_TRAIT_COMMODORE, LF_IMAGE_FORMAT_UNKNOWN},
		{&df_file_group_commodore, "p00", "Commodore 64 program saved by PC64", DF_FILE_TRAIT_COMMODORE,
	     LF_IMAGE_FORMAT_UNKNOWN},
	};

	state.groups[0] = &df_file_group_folder;
	state.groups[1] = &df_file_group_photo;
	state.groups[2] = &df_file_group_video;
	state.groups[3] = &df_file_group_audio;
	state.groups[4] = &df_file_group_archive;
	state.groups[5] = &df_file_group_commodore;
	state.groups[6] = &df_file_group_other;

	/* What the file types hold lives as long as the process, whichever allocator is installed when it grows. */
	df_hash_init(&state.types_by_name);
	state.types_by_name.alloc = df_alloc_process();
	df_array_init(&state.installed_tools, sizeof(df_file_tool));
	state.installed_tools.alloc = df_alloc_process();
	df_array_init(&state.map_links, sizeof(df_file_map_link));
	state.map_links.alloc = df_alloc_process();
	df_array_init(&state.op_stats, sizeof(df_file_op_row));
	state.op_stats.alloc = df_alloc_process();
	for (size_t i = 0; i < DF_FILE_GROUP_MAX_COUNT; i++)
	{
		df_array_init(&state.group_tools[i], sizeof(const df_file_tool*));
		state.group_tools[i].alloc = df_alloc_process();
	}
	for (size_t i = 0; i < DF_MAX_FILE_TYPES; i++)
	{
		df_array_init(&state.type_tools[i], sizeof(const df_file_tool*));
		state.type_tools[i].alloc = df_alloc_process();
	}

	const size_t seed_count = sizeof seeds / sizeof seeds[0];
	LD_CHECK(seed_count <= DF_MAX_FILE_TYPES);
	state.type_count = seed_count;

	for (size_t i = 0; i < seed_count; i++)
	{
		df_file_type* ft = &state.types[i];
		if (seeds[i].still_format != LF_IMAGE_FORMAT_UNKNOWN)
		{
			*ft = df_still_file_type(seeds[i].still_format);
		}
		else
		{
			memset(ft, 0, sizeof *ft);
			ft->group = seeds[i].group;
			ft->extension = seeds[i].extension != NULL ? df_cs(seeds[i].extension) : df_string_empty();
			ft->text = seeds[i].text != NULL ? df_cs(seeds[i].text) : df_string_empty();
			ft->traits = seeds[i].traits;
			ft->icon = DF_ICON_DOCUMENT;
		}
		ft->index = (uint32_t)i;
		state.type_refs[i] = ft;

		for (size_t s = 0; s < ft->group->sidecar_count; s++)
		{
			add_sidecar_unique(ft, ft->group->sidecars[s]);
		}
		sort_sidecars(ft);

		if (df_file_type_has_trait(ft, DF_FILE_TRAIT_DISK_IMAGE))
		{
			ft->icon = DF_ICON_FLOPPY;
		}
		else if (ft->group == &df_file_group_commodore && dd_string_eq(ft->extension, df_cs("crt")))
		{
			ft->icon = DF_ICON_CARTRIDGE;
		}
		if (ft->icon == DF_ICON_DOCUMENT)
		{
			ft->icon = ft->group->icon;
		}

		if (ft->extension.len > 0)
		{
			dd_string parts[16];
			size_t part_count = 0;
			(void)txt_str_split(ft->extension, true, NULL, dd_slice_string_make(parts, 16), &part_count);
			for (size_t p = 0; p < part_count && p < 16; p++)
			{
				const dd_string ext = df_intern(txt_str_trim(parts[p]));
				if (ext.len > 0)
				{
					(void)df_hash_put(&state.types_by_name, df_hash_string_nocase(ext), (uint64_t)i);
				}
			}
		}
	}

	df_register_file_group_spellings();
	df_av_initialise();
}

void df_load_file_types(void)
{
	sys_mutex_lock_exclusive(&state.init_lock);
	if (!state.loaded)
	{
		build_file_types();
		state.loaded = true;
	}
	sys_mutex_unlock_exclusive(&state.init_lock);
}

/* ---- Tool scanning and application --------------------------------------------------------------------------- */

enum
{
	DF_MAX_TOOL_SCAN_DEPTH = 4
};

static dd_string combine_path_buf(dd_string folder, dd_string name, dd_slice_u8 out)
{
	txt_str_out b = txt_str_out_make(out);
	txt_str_out_add(&b, folder);
	if (folder.len > 0)
	{
		const uint8_t last = folder.p[folder.len - 1];
		if (last != '\\' && last != '/')
		{
			txt_str_out_byte(&b, df_path_separator());
		}
	}
	txt_str_out_add(&b, name);
	return txt_str_out_text(&b);
}

static void find_executables(dd_string folder, int32_t depth, const df_hash* wanted, df_hash* found_exes,
                             df_array* found_paths)
{
	if (found_exes->count >= wanted->count || folder.len == 0)
	{
		return;
	}

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
	dd_pack pack = {0};
	pack.alloc = df_alloc();
	const dd_block* listing = NULL;
	dd_error err = {0};

	if (sys_listing_list(folder, true, &scratch, &pack, &listing, &err) != DD_OK || listing == NULL)
	{
		dd_arena_free(&scratch);
		return;
	}

	size_t count = 0;
	const sys_entry* entries = sys_listing_entries(listing, &count);

	for (size_t i = 0; i < count; i++)
	{
		const sys_entry* e = &entries[i];
		if ((e->flags & SYS_STATE_DIRECTORY) != 0)
		{
			continue;
		}
		const dd_string name = sys_listing_name(listing, e);
		const dd_string ext = sys_path_extension(name);
		if (df_text_ieq(ext, df_cs(".exe")))
		{
			const dd_string stem = dd_string_make(name.p, name.len - ext.len);
			const uint64_t key = df_hash_string_nocase(stem);
			if (df_hash_get(wanted, key, NULL) && !df_hash_get(found_exes, key, NULL))
			{
				char pbuf[DF_PATH_CAP];
				const dd_string full = combine_path_buf(folder, name, dd_slice_of(pbuf, sizeof pbuf - 1));
				const size_t idx = found_paths->count;
				dd_string* slot = (dd_string*)df_array_push(found_paths);
				if (slot != NULL)
				{
					*slot = df_intern(full);
					(void)df_hash_put(found_exes, key, (uint64_t)idx);
				}
			}
		}
	}

	if (depth < DF_MAX_TOOL_SCAN_DEPTH)
	{
		for (size_t i = 0; i < count; i++)
		{
			const sys_entry* e = &entries[i];
			if ((e->flags & SYS_STATE_DIRECTORY) == 0)
			{
				continue;
			}
			const dd_string name = sys_listing_name(listing, e);
			char sbuf[DF_PATH_CAP];
			const dd_string sub = combine_path_buf(folder, name, dd_slice_of(sbuf, sizeof sbuf - 1));
			find_executables(sub, depth + 1, wanted, found_exes, found_paths);
		}
	}

	if (pack.allocated)
	{
		dd_block_free(listing, pack.alloc);
	}
	dd_arena_free(&scratch);
}

static bool is_web_url(dd_string url)
{
	return txt_str_starts(url, df_cs("https://")) || txt_str_starts(url, df_cs("http://"));
}

static void add_built_in_map_links(df_array* map_links)
{
	static const struct
	{
		const char* text;
		const char* url;
	} defaults[] = {
		{"Google Maps", "https://www.google.com/maps/place/{latitude},{longitude}"},
		{"Google Earth", "https://earth.google.com/web/search/{latitude},{longitude}"},
		{"Bing Maps", "https://www.bing.com/maps?cp={latitude}~{longitude}&lvl=17&style=h"},
		{"OpenStreetMap",
	     "https://www.openstreetmap.org/?mlat={latitude}&mlon={longitude}#map=17/{latitude}/{longitude}"},
		{"Apple Maps", "https://maps.apple.com/?ll={latitude},{longitude}&q=Photo%20Location"},
	};
	for (size_t i = 0; i < sizeof defaults / sizeof defaults[0]; i++)
	{
		df_file_map_link* link = (df_file_map_link*)df_array_push(map_links);
		if (link != NULL)
		{
			link->text = df_intern(df_cs(defaults[i].text));
			link->url = df_intern(df_cs(defaults[i].url));
		}
	}
}

static void parse_tool_folders(const txt_json* doc, txt_json_node val, df_array* tool_paths)
{
	if (txt_json_kind_of(doc, val) != TXT_JSON_ARRAY)
	{
		return;
	}
	const size_t n = txt_json_element_count(doc, val);
	for (size_t i = 0; i < n; i++)
	{
		const txt_json_node elem = txt_json_element(doc, val, i);
		if (txt_json_kind_of(doc, elem) == TXT_JSON_STRING)
		{
			dd_string* slot = (dd_string*)df_array_push(tool_paths);
			if (slot != NULL)
			{
				*slot = df_intern(txt_json_string(doc, elem));
			}
		}
	}
}

static void parse_tool_apps(const txt_json* doc, txt_json_node val, df_array* tools)
{
	if (txt_json_kind_of(doc, val) != TXT_JSON_ARRAY)
	{
		return;
	}
	const size_t n = txt_json_element_count(doc, val);
	for (size_t i = 0; i < n; i++)
	{
		const txt_json_node app = txt_json_element(doc, val, i);
		if (txt_json_kind_of(doc, app) != TXT_JSON_OBJECT)
		{
			continue;
		}
		df_file_tool tool = {0};
		const size_t m = txt_json_member_count(doc, app);
		for (size_t j = 0; j < m; j++)
		{
			const dd_string key = txt_json_member_key(doc, app, j);
			const txt_json_node mv = txt_json_member_value(doc, app, j);
			if (txt_json_kind_of(doc, mv) != TXT_JSON_STRING)
			{
				continue;
			}
			const dd_string str = txt_json_string(doc, mv);
			if (df_text_ieq(key, df_cs("exe")))
			{
				tool.exe = df_intern(str);
			}
			else if (df_text_ieq(key, df_cs("invoke")))
			{
				tool.invoke_text = df_intern(str);
			}
			else if (df_text_ieq(key, df_cs("text")))
			{
				tool.text = df_intern(str);
			}
			else if (df_text_ieq(key, df_cs("extensions")))
			{
				tool.extensions = df_intern(str);
			}
			else if (df_text_ieq(key, df_cs("group")))
			{
				tool.group = df_intern(str);
			}
		}
		if (tool.exe.len > 0 && tool.invoke_text.len > 0)
		{
			df_file_tool* slot = (df_file_tool*)df_array_push(tools);
			if (slot != NULL)
			{
				*slot = tool;
			}
		}
	}
}

static void parse_tool_maps(const txt_json* doc, txt_json_node val, df_array* map_links)
{
	if (txt_json_kind_of(doc, val) != TXT_JSON_ARRAY)
	{
		return;
	}
	const size_t n = txt_json_element_count(doc, val);
	for (size_t i = 0; i < n; i++)
	{
		const txt_json_node map = txt_json_element(doc, val, i);
		if (txt_json_kind_of(doc, map) != TXT_JSON_OBJECT)
		{
			continue;
		}
		df_file_map_link link = {0};
		const size_t m = txt_json_member_count(doc, map);
		for (size_t j = 0; j < m; j++)
		{
			const dd_string key = txt_json_member_key(doc, map, j);
			const txt_json_node mv = txt_json_member_value(doc, map, j);
			if (txt_json_kind_of(doc, mv) != TXT_JSON_STRING)
			{
				continue;
			}
			const dd_string str = txt_json_string(doc, mv);
			if (df_text_ieq(key, df_cs("text")))
			{
				link.text = df_intern(str);
			}
			else if (df_text_ieq(key, df_cs("url")))
			{
				link.url = df_intern(str);
			}
		}
		if (link.text.len > 0 && is_web_url(link.url))
		{
			df_file_map_link* slot = (df_file_map_link*)df_array_push(map_links);
			if (slot != NULL)
			{
				*slot = link;
			}
		}
	}
}

static void parse_tools_json(dd_string json, df_array* tool_paths, df_array* tools, df_array* map_links)
{
	if (json.len == 0)
	{
		return;
	}
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
	dd_pack pack = {0};
	pack.alloc = df_alloc();
	const txt_json* doc = NULL;
	dd_error err = {0};

	if (txt_json_parse(json, &scratch, &pack, &doc, &err) != DD_OK || doc == NULL)
	{
		df_log(df_cs("scan_tools"), df_cs(err.text));
		dd_arena_free(&scratch);
		return;
	}

	const txt_json_node root = txt_json_root(doc);
	if (txt_json_kind_of(doc, root) == TXT_JSON_OBJECT)
	{
		const txt_json_node tools_member = txt_json_find(doc, root, df_cs("tools"));
		if (tools_member != TXT_JSON_NONE && txt_json_kind_of(doc, tools_member) == TXT_JSON_OBJECT)
		{
			const size_t n = txt_json_member_count(doc, tools_member);
			for (size_t i = 0; i < n; i++)
			{
				const dd_string name = txt_json_member_key(doc, tools_member, i);
				const txt_json_node val = txt_json_member_value(doc, tools_member, i);
				if (df_text_ieq(name, df_cs("folders")))
				{
					parse_tool_folders(doc, val, tool_paths);
				}
				else if (df_text_ieq(name, df_cs("apps")))
				{
					parse_tool_apps(doc, val, tools);
				}
				else if (df_text_ieq(name, df_cs("maps")))
				{
					parse_tool_maps(doc, val, map_links);
				}
			}
		}
	}

	if (pack.allocated)
	{
		dd_block_free(&doc->block, pack.alloc);
	}
	dd_arena_free(&scratch);
}

void df_file_tools_result_init(df_file_tools_result* r)
{
	df_array_init(&r->tools, sizeof(df_file_tool));
	df_array_init(&r->map_links, sizeof(df_file_map_link));
}

void df_file_tools_result_free(df_file_tools_result* r)
{
	df_array_free(&r->tools);
	df_array_free(&r->map_links);
}

void df_scan_tools(df_file_tools_result* out)
{
	df_file_tools_result_init(out);

	df_array tool_paths;
	df_array candidate_tools;
	df_array_init(&tool_paths, sizeof(dd_string));
	df_array_init(&candidate_tools, sizeof(df_file_tool));

	char path_buf[DF_PATH_CAP];
	const dd_string cfg_path = df_probe_data_file(df_cs("diffractor-tools.json"),
	                                              dd_slice_of(path_buf, sizeof path_buf));
	if (cfg_path.len > 0)
	{
		size_t needed = 0;
		dd_error err = {0};
		if (sys_file_read_all(cfg_path, dd_slice_u8_make(NULL, 0), &needed, &err) == DD_TOO_SMALL && needed > 0 &&
		    needed <= 16u * 1024u * 1024u)
		{
			uint8_t* buf = (uint8_t*)dd_alloc(df_alloc(), needed);
			if (buf != NULL)
			{
				size_t got = 0;
				if (sys_file_read_all(cfg_path, dd_slice_u8_make(buf, needed), &got, &err) == DD_OK)
				{
					parse_tools_json(dd_string_make(buf, got), &tool_paths, &candidate_tools, &out->map_links);
				}
				dd_free(df_alloc(), buf, needed);
			}
		}
	}

	df_hash wanted;
	df_hash found_exes;
	df_array found_paths;
	df_hash_init(&wanted);
	df_hash_init(&found_exes);
	df_array_init(&found_paths, sizeof(dd_string));

	for (size_t i = 0; i < candidate_tools.count; i++)
	{
		const df_file_tool* t = (const df_file_tool*)df_array_at(&candidate_tools, i);
		(void)df_hash_put(&wanted, df_hash_string_nocase(t->exe), 1);
	}

	for (size_t i = 0; i < tool_paths.count; i++)
	{
		const dd_string folder = *(const dd_string*)df_array_at(&tool_paths, i);
		find_executables(folder, 1, &wanted, &found_exes, &found_paths);
	}

	for (size_t i = 0; i < candidate_tools.count; i++)
	{
		df_file_tool t = *(const df_file_tool*)df_array_at(&candidate_tools, i);
		uint64_t idx = 0;
		if (!df_hash_get(&found_exes, df_hash_string_nocase(t.exe), &idx) || (size_t)idx >= found_paths.count)
		{
			continue;
		}
		t.exe_path = *(const dd_string*)df_array_at(&found_paths, (size_t)idx);
		df_file_tool* slot = (df_file_tool*)df_array_push(&out->tools);
		if (slot != NULL)
		{
			*slot = t;
		}
	}

	if (out->map_links.count == 0)
	{
		add_built_in_map_links(&out->map_links);
	}

	df_array_free(&found_paths);
	df_hash_free(&found_exes);
	df_hash_free(&wanted);
	df_array_free(&candidate_tools);
	df_array_free(&tool_paths);
}

static void append_unique_tool_ptr(df_array* dst, const df_file_tool* tool)
{
	for (size_t i = 0; i < dst->count; i++)
	{
		const df_file_tool* existing = *(const df_file_tool* const*)df_array_at(dst, i);
		if (existing == tool)
		{
			return;
		}
	}
	const df_file_tool** slot = (const df_file_tool**)df_array_push(dst);
	if (slot != NULL)
	{
		*slot = tool;
	}
}

void df_apply_tools(df_file_tools_result* result)
{
	df_load_file_types();

	df_array_clear(&state.installed_tools);
	(void)df_array_copy(&state.installed_tools, &result->tools);

	for (size_t i = 0; i < state.type_count; i++)
	{
		df_array_clear(&state.type_tools[i]);
	}
	for (size_t i = 0; i < DF_FILE_GROUP_MAX_COUNT; i++)
	{
		df_array_clear(&state.group_tools[i]);
	}

	for (size_t t_idx = 0; t_idx < state.installed_tools.count; t_idx++)
	{
		const df_file_tool* tool = (const df_file_tool*)df_array_at(&state.installed_tools, t_idx);

		if (tool->extensions.len > 0)
		{
			dd_string exts[32];
			size_t ext_count = 0;
			(void)txt_str_split(tool->extensions, true, NULL, dd_slice_string_make(exts, 32), &ext_count);
			for (size_t e = 0; e < ext_count && e < 32; e++)
			{
				const dd_string ext = txt_str_trim(exts[e]);
				uint64_t ft_idx = 0;
				if (ext.len > 0 && df_hash_get(&state.types_by_name, df_hash_string_nocase(ext), &ft_idx) &&
				    (size_t)ft_idx < state.type_count)
				{
					append_unique_tool_ptr(&state.type_tools[(size_t)ft_idx], tool);
				}
			}
		}

		if (tool->group.len > 0)
		{
			for (size_t g = 0; g < DF_FILE_GROUP_MAX_COUNT; g++)
			{
				if (df_text_ieq(state.groups[g]->name, tool->group))
				{
					append_unique_tool_ptr(&state.group_tools[g], tool);
				}
			}
		}
	}

	df_array_clear(&state.map_links);
	(void)df_array_copy(&state.map_links, &result->map_links);
	df_file_tools_result_free(result);
}

dd_status df_file_type_all_tools(df_file_type_ref ft, df_array* out)
{
	df_load_file_types();
	if (ft == NULL)
	{
		return DD_OK;
	}
	if (ft->index < state.type_count)
	{
		const df_array* tt = &state.type_tools[ft->index];
		for (size_t i = 0; i < tt->count; i++)
		{
			append_unique_tool_ptr(out, *(const df_file_tool* const*)df_array_at(tt, i));
		}
	}
	if (ft->group != NULL && ft->group->id >= 0 && ft->group->id < DF_FILE_GROUP_MAX_COUNT)
	{
		const df_array* gt = &state.group_tools[ft->group->id];
		for (size_t i = 0; i < gt->count; i++)
		{
			append_unique_tool_ptr(out, *(const df_file_tool* const*)df_array_at(gt, i));
		}
	}
	return DD_OK;
}

df_file_group_ref_view df_all_file_groups(void)
{
	df_load_file_types();
	df_file_group_ref_view v = {state.groups, DF_FILE_GROUP_MAX_COUNT};
	return v;
}

df_file_type_ref_view df_all_file_types(void)
{
	df_load_file_types();
	df_file_type_ref_view v = {state.type_refs, state.type_count};
	return v;
}

df_file_map_link_view df_all_map_links(void)
{
	df_file_map_link_view v = {(const df_file_map_link*)state.map_links.p, state.map_links.count};
	return v;
}

/* ---- File operation stats & test hooks ----------------------------------------------------------------------- */

void df_record_file_op(df_file_type_ref ft, df_file_op_stat stat)
{
	if (ft == NULL || (size_t)stat >= DF_FILE_OP_COUNT)
	{
		return;
	}
	sys_mutex_lock_exclusive(&state.op_stats_lock);
	if (state.op_stats.stride == 0)
	{
		df_array_init(&state.op_stats, sizeof(df_file_op_row));
		state.op_stats.alloc = df_alloc_process();
	}
	df_file_op_row* found = NULL;
	for (size_t i = 0; i < state.op_stats.count; i++)
	{
		df_file_op_row* row = (df_file_op_row*)df_array_at(&state.op_stats, i);
		if (row->ft == ft)
		{
			found = row;
			break;
		}
	}
	if (found == NULL)
	{
		found = (df_file_op_row*)df_array_push(&state.op_stats);
		if (found != NULL)
		{
			found->ft = ft;
		}
	}
	if (found != NULL)
	{
		found->counts[stat] += 1;
	}
	sys_mutex_unlock_exclusive(&state.op_stats_lock);
}

static uint64_t row_total(const df_file_op_row* r)
{
	uint64_t sum = 0;
	for (size_t i = 0; i < DF_FILE_OP_COUNT; i++)
	{
		sum += r->counts[i];
	}
	return sum;
}

static int32_t cmp_op_row_desc(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const uint64_t ta = row_total((const df_file_op_row*)a);
	const uint64_t tb = row_total((const df_file_op_row*)b);
	if (ta != tb)
	{
		return ta > tb ? -1 : 1;
	}
	return 0;
}

void df_log_file_op_summary(void)
{
	df_array rows;
	df_array_init(&rows, sizeof(df_file_op_row));

	sys_mutex_lock_exclusive(&state.op_stats_lock);
	if (state.op_stats.count > 0)
	{
		(void)df_array_copy(&rows, &state.op_stats);
	}
	sys_mutex_unlock_exclusive(&state.op_stats_lock);

	if (rows.count == 0)
	{
		df_array_free(&rows);
		return;
	}

	(void)df_array_sort(&rows, cmp_op_row_desc, NULL);

	char report[DF_MESSAGE_CAP];
	txt_str_out out = txt_str_out_make(dd_slice_of(report, sizeof report - 1));
	txt_str_out_add(&out, df_cs("\n### Diffractor file operation results\n\n"
	                            "| File type | In-place capability | Reads | In-place writes | Replacements | "
	                            "Sidecars | Write failures |\n"
	                            "|---|---|---:|---:|---:|---:|---:|\n"));

	uint64_t totals[DF_FILE_OP_COUNT] = {0};
	for (size_t i = 0; i < rows.count; i++)
	{
		const df_file_op_row* r = (const df_file_op_row*)df_array_at(&rows, i);
		for (size_t j = 0; j < DF_FILE_OP_COUNT; j++)
		{
			totals[j] += r->counts[j];
		}
		dd_string gname = r->ft->extension;
		const void* comma = gname.len > 0 ? memchr(gname.p, ',', gname.len) : NULL;
		if (comma != NULL)
		{
			gname.len = (size_t)((const uint8_t*)comma - gname.p);
		}
		const char* cap = df_file_type_has_trait(r->ft, DF_FILE_TRAIT_IN_PLACE_METADATA) ? "if it fits" : "-";
		char line[512];
		const int n = snprintf(line, sizeof line,
		                       "| %.*s | %s | %" PRIu64 " | %" PRIu64 " | %" PRIu64 " | %" PRIu64 " | %" PRIu64 " |\n",
		                       (int)gname.len, (const char*)gname.p, cap, r->counts[0], r->counts[1], r->counts[2],
		                       r->counts[3], r->counts[4]);
		if (n > 0)
		{
			txt_str_out_add(&out, dd_string_make((const uint8_t*)line, (size_t)n));
		}
	}

	char tline[512];
	const int tn = snprintf(tline, sizeof tline,
	                        "| **Total** | - | %" PRIu64 " | %" PRIu64 " | %" PRIu64 " | %" PRIu64 " | %" PRIu64 " |\n",
	                        totals[0], totals[1], totals[2], totals[3], totals[4]);
	if (tn > 0)
	{
		txt_str_out_add(&out, dd_string_make((const uint8_t*)tline, (size_t)tn));
	}

	df_log(df_cs("perf file types"), txt_str_out_text(&out));
	df_array_free(&rows);
}

void df_files_test_fail_next_webp_chunk(dd_string fourcc)
{
	(void)df_text_copy(dd_slice_of(state.fail_next_webp_chunk, sizeof state.fail_next_webp_chunk), fourcc);
}

dd_string df_files_take_fail_next_webp_chunk(dd_slice_u8 out)
{
	if (state.fail_next_webp_chunk[0] == '\0')
	{
		return df_string_empty();
	}
	const dd_string res = df_text_copy(out, df_cs(state.fail_next_webp_chunk));
	state.fail_next_webp_chunk[0] = '\0';
	return res;
}

void df_files_test_set_jpeg_photoshop_resource_cap(size_t bytes)
{
	state.jpeg_photoshop_cap = bytes;
}

size_t df_files_test_jpeg_photoshop_resource_cap(void)
{
	return state.jpeg_photoshop_cap;
}

void df_files_set_before_update_publish_hook(void (*fn)(void* ctx, dd_string destination), void* ctx)
{
	state.before_publish_fn = fn;
	state.before_publish_ctx = ctx;
}

static void before_publish_test_trampoline(void* ctx, dd_string destination)
{
	(void)ctx;
	if (state.before_publish_test_fn != NULL)
	{
		state.before_publish_test_fn(destination);
	}
}

void df_files_set_before_update_publish_for_test(void (*fn)(dd_string path))
{
	state.before_publish_test_fn = fn;
	df_files_set_before_update_publish_hook(fn != NULL ? before_publish_test_trampoline : NULL, NULL);
}

void df_files_call_before_update_publish(dd_string destination)
{
	if (state.before_publish_fn != NULL)
	{
		state.before_publish_fn(state.before_publish_ctx, destination);
	}
}

/* ---- Record lifecycle helpers -------------------------------------------------------------------------------- */

void df_picture_signal_init(df_picture_signal* s)
{
	memset(s, 0, sizeof *s);
	df_array_init(&s->profile, sizeof(uint8_t));
}

void df_picture_signal_free(df_picture_signal* s)
{
	df_array_free(&s->profile);
	memset(s, 0, sizeof *s);
}

dd_status df_picture_signal_copy(df_picture_signal* dst, const df_picture_signal* src)
{
	dst->has_hdr = src->has_hdr;
	dst->hdr = src->hdr;
	dst->narrowed = src->narrowed;
	dst->tone_mapped = src->tone_mapped;
	dst->gain_map = src->gain_map;
	return df_array_copy(&dst->profile, &src->profile);
}

void df_gain_map_surface_init(df_gain_map_surface* g)
{
	memset(g, 0, sizeof *g);
	g->metadata = lf_gain_map_metadata_default();
}

void df_gain_map_surface_free(df_gain_map_surface* g)
{
	df_image_release(g->pixels);
	memset(g, 0, sizeof *g);
}

void df_gain_map_surface_copy(df_gain_map_surface* dst, const df_gain_map_surface* src)
{
	const df_image* retained = df_image_retain(src->pixels);
	df_image_release(dst->pixels);
	dst->pixels = retained;
	dst->metadata = src->metadata;
}

void df_file_load_result_init(df_file_load_result* r)
{
	memset(r, 0, sizeof *r);
	df_picture_signal_init(&r->signal);
}

void df_file_load_result_free(df_file_load_result* r)
{
	df_image_release(r->s);
	df_encoded_image_release(r->i);
	df_picture_signal_free(&r->signal);
	memset(r, 0, sizeof *r);
}

void df_file_load_result_clear(df_file_load_result* r)
{
	df_image_release(r->s);
	r->s = NULL;
	df_encoded_image_release(r->i);
	r->i = NULL;
	r->success = false;
	r->is_preview = false;
	r->reason = DF_LOAD_FAILURE_NONE;
	r->source_dimensions = (ld_size){0, 0};
	df_array_clear(&r->signal.profile);
	r->signal.has_hdr = false;
	memset(&r->signal.hdr, 0, sizeof r->signal.hdr);
	r->signal.narrowed = false;
	r->signal.tone_mapped = false;
	r->signal.gain_map = false;
}

dd_status df_file_load_result_copy(df_file_load_result* dst, const df_file_load_result* src)
{
	const df_image* s_ret = df_image_retain(src->s);
	const df_encoded_image* i_ret = df_encoded_image_retain(src->i);
	const dd_status st = df_picture_signal_copy(&dst->signal, &src->signal);
	if (st != DD_OK)
	{
		df_image_release(s_ret);
		df_encoded_image_release(i_ret);
		return st;
	}
	df_image_release(dst->s);
	df_encoded_image_release(dst->i);
	dst->s = s_ret;
	dst->i = i_ret;
	dst->success = src->success;
	dst->is_preview = src->is_preview;
	dst->reason = src->reason;
	dst->source_dimensions = src->source_dimensions;
	return DD_OK;
}

df_file_encode_params df_file_encode_params_default(void)
{
	df_file_encode_params p;
	memset(&p, 0, sizeof p);
	p.jpeg_save_quality = 85;
	p.webp_quality = 70;
	p.jxl_quality = 90;
	p.avif_quality = 75;
	p.avif_bit_depth = 10;
	return p;
}

void df_file_scan_result_init(df_file_scan_result* r)
{
	memset(r, 0, sizeof *r);
	r->orientation = DD_ORIENTATION_TOP_LEFT;
	r->colour_primaries = 2;
	r->colour_transfer = 2;
	r->gps = df_gps_empty();
	df_array_init(&r->xmp_packet, sizeof(uint8_t));
	df_metadata_kv_list_init(&r->ffmpeg_metadata);
	df_metadata_kv_list_init(&r->libraw_metadata);
	df_metadata_kv_list_init(&r->structure_metadata);
	df_array_init(&r->keywords, sizeof(dd_string));
	df_array_init(&r->windows_categories, sizeof(dd_string));
}

void df_file_scan_result_free(df_file_scan_result* r)
{
	df_encoded_image_release(r->thumbnail_image);
	df_image_release(r->thumbnail_surface);
	df_encoded_image_release(r->cover_art);
	df_encoded_image_release(r->full_image);
	if (r->still != NULL && r->still_allocated)
	{
		dd_block_free(&r->still->block, r->still_alloc);
	}
	if (r->media != NULL && r->media_allocated)
	{
		dd_block_free(&r->media->block, r->media_alloc);
	}
	if (r->nfo != NULL)
	{
		dd_free(df_alloc(), r->nfo, sizeof *r->nfo);
	}
	df_array_free(&r->xmp_packet);
	df_metadata_kv_list_free(&r->ffmpeg_metadata);
	df_metadata_kv_list_free(&r->libraw_metadata);
	df_metadata_kv_list_free(&r->structure_metadata);
	df_array_free(&r->keywords);
	df_array_free(&r->windows_categories);
	memset(r, 0, sizeof *r);
}

void df_file_update_result_init(df_file_update_result* r)
{
	memset(r, 0, sizeof *r);
	df_file_scan_result_init(&r->scan);
	df_file_load_result_init(&r->loaded);
	r->repair_ended_at = -1.0;
}

void df_file_update_result_free(df_file_update_result* r)
{
	sys_file_close(&r->op.coherent_handle);
	sys_file_close(&r->display_handle);
	df_file_scan_result_free(&r->scan);
	df_file_load_result_free(&r->loaded);
	memset(r, 0, sizeof *r);
}

void df_media_scan_read_init(df_media_scan_read* r)
{
	memset(r, 0, sizeof *r);
	df_array_init(&r->cover_art, sizeof(uint8_t));
}

void df_media_scan_read_free(df_media_scan_read* r)
{
	if (r->scan != NULL && r->scan_allocated)
	{
		dd_block_free(&r->scan->block, r->scan_alloc);
	}
	df_array_free(&r->cover_art);
	memset(r, 0, sizeof *r);
}

void df_face_name_edits_init(df_face_name_edits* f)
{
	memset(f, 0, sizeof *f);
	df_array_init(&f->edits, sizeof(df_face_name_edit));
	f->orientation = DD_ORIENTATION_TOP_LEFT;
}

void df_face_name_edits_free(df_face_name_edits* f)
{
	df_array_free(&f->edits);
	memset(f, 0, sizeof *f);
}

dd_status df_face_name_edits_copy(df_face_name_edits* dst, const df_face_name_edits* src)
{
	dst->stored = src->stored;
	dst->orientation = src->orientation;
	return df_array_copy(&dst->edits, &src->edits);
}

void df_metadata_edits_init(df_metadata_edits* m)
{
	memset(m, 0, sizeof *m);
	df_tag_set_init(&m->add_tags);
	df_tag_set_init(&m->remove_tags);
	m->location_coordinate = df_gps_empty();
	df_face_name_edits_init(&m->faces);
}

static void metadata_edits_free_owners(df_metadata_edits* m)
{
	df_tag_set_free(&m->add_tags);
	df_tag_set_free(&m->remove_tags);
	df_face_name_edits_free(&m->faces);
}

void df_metadata_edits_free(df_metadata_edits* m)
{
	metadata_edits_free_owners(m);
	memset(m, 0, sizeof *m);
}

dd_status df_metadata_edits_copy(df_metadata_edits* dst, const df_metadata_edits* src)
{
	df_tag_set add_tags;
	df_tag_set remove_tags;
	df_face_name_edits faces;
	df_tag_set_init(&add_tags);
	df_tag_set_init(&remove_tags);
	df_face_name_edits_init(&faces);

	dd_status st = df_tag_set_copy(&add_tags, &src->add_tags);
	if (st == DD_OK)
	{
		st = df_tag_set_copy(&remove_tags, &src->remove_tags);
	}
	if (st == DD_OK)
	{
		st = df_face_name_edits_copy(&faces, &src->faces);
	}
	if (st != DD_OK)
	{
		df_tag_set_free(&add_tags);
		df_tag_set_free(&remove_tags);
		df_face_name_edits_free(&faces);
		return st;
	}

	/* With a self-copy, replace only the owners: the other fields are already in place. */
	metadata_edits_free_owners(dst);
	if (dst != src)
	{
		*dst = *src;
	}
	dst->add_tags = add_tags;
	dst->remove_tags = remove_tags;
	dst->faces = faces;
	return DD_OK;
}

bool df_metadata_edits_has_changes(const df_metadata_edits* m)
{
	return m->has_title || m->has_copyright_notice || m->has_copyright_creator || m->has_copyright_source ||
	       m->has_copyright_credit || m->has_copyright_url || m->has_description || m->has_comment || m->has_synopsis ||
	       m->has_artist || m->has_album || m->has_album_artist || m->has_genre || m->has_show ||
	       m->has_date_original || m->has_date_created || m->has_season || m->has_episode || m->has_year ||
	       m->has_rating || m->has_label || m->has_track_num || m->has_disk_num || m->has_location_coordinate ||
	       m->has_location_place || m->has_location_state || m->has_location_country || m->has_orientation ||
	       !df_tag_set_is_empty(&m->add_tags) || !df_tag_set_is_empty(&m->remove_tags) || m->remove_rating ||
	       m->remove_location_coordinate || (m->has_faces && m->faces.edits.count > 0);
}

/* ---- Clipboard image ----------------------------------------------------------------------------------------- */

dd_status df_clipboard_set_loaded_image(const df_file_load_result* loaded)
{
	if (loaded == NULL || !loaded->success)
	{
		return DD_INVALID_ARGUMENT;
	}
	const df_image* s = df_file_load_result_to_surface(loaded, (ld_size){0, 0}, false, NULL, 0,
	                                                   DF_DECODE_INTENT_DISPLAY);
	if (s == NULL)
	{
		df_log(df_cs("df_clipboard_set_loaded_image"), df_cs("clipboard image could not be decoded"));
		return DD_INVALID_ARGUMENT;
	}

	dd_image_view view = df_image_view(s);
	view.orientation = DD_ORIENTATION_TOP_LEFT;

	dd_arena out_arena;
	dd_arena_init_growable(&out_arena, df_alloc(), 16 * 1024);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
	dd_memory_file mf;
	dd_memory_file_growable(&mf, &out_arena);
	const dd_file_writer writer = dd_memory_file_writer(&mf);
	lf_embedded_metadata none = {0};
	dd_error err = {0};
	const dd_status enc_st = lf_encode_png(&view, &none, df_alloc(), &scratch, &writer, NULL, &err);

	pf_clip_data clip = {0};
	clip.image = view;
	if (enc_st == DD_OK)
	{
		clip.png = dd_memory_file_bytes(&mf);
	}
	const dd_status st = pf_clipboard_set(&clip);

	dd_arena_free(&scratch);
	dd_arena_free(&out_arena);
	df_image_release(s);
	return st;
}

/* ---- File load result methods -------------------------------------------------------------------------------- */

ld_size df_file_load_result_dimensions(const df_file_load_result* r)
{
	if (r != NULL && r->success)
	{
		if (df_encoded_image_is_valid(r->i))
		{
			return r->i->dimensions;
		}
		if (r->s != NULL)
		{
			return (ld_size){r->s->pixels.width, r->s->pixels.height};
		}
	}
	return (ld_size){0, 0};
}

const df_image* df_file_load_result_to_surface(const df_file_load_result* r, ld_size scale_hint, bool can_use_yuv,
                                               const df_cancel* cancel, uint32_t cancel_gen, df_decode_intent intent)
{
	if (r == NULL || !r->success)
	{
		return NULL;
	}

	df_files ff;
	if (df_files_init(&ff) != DD_OK)
	{
		return NULL;
	}

	const df_image* result = NULL;
	if (r->s != NULL)
	{
		const df_image* fitted = df_files_fit_within(&ff, r->s, scale_hint);
		if (fitted != NULL)
		{
			if (intent == DF_DECODE_INTENT_EDIT)
			{
				result = fitted;
			}
			else if (r->signal.has_hdr && draw_pixel_is_wide(fitted->pixels.format))
			{
				result = df_sdr_rendition(fitted, &r->signal.hdr, false);
				df_image_release(fitted);
			}
			else if (r->signal.profile.count > 0)
			{
				result = df_profile_rendition(fitted, dd_view_u8_make(r->signal.profile.p, r->signal.profile.count),
				                              false);
				df_image_release(fitted);
			}
			else if (!draw_pixel_is_wide(fitted->pixels.format))
			{
				result = fitted;
			}
			else
			{
				const dd_pixel_format dst_fmt = draw_pixel_has_alpha(fitted->pixels.format) ? DD_PIXEL_BGRA8
				                                                                            : DD_PIXEL_BGRX8;
				df_image* narrow = df_image_create(dst_fmt, fitted->pixels.width, fitted->pixels.height);
				if (narrow != NULL)
				{
					narrow->orientation = fitted->orientation;
					if (draw_surface_to_8_bit(df_image_view(fitted), narrow->pixels) == DD_OK)
					{
						result = narrow;
					}
					else
					{
						df_image_release(narrow);
					}
				}
				df_image_release(fitted);
			}
		}
	}
	else if (df_encoded_image_is_valid(r->i))
	{
		result = df_files_image_to_surface(&ff, r->i, scale_hint, can_use_yuv, cancel, cancel_gen, intent);
	}

	df_files_free(&ff);
	return result;
}

draw_pixel_difference df_file_load_result_calc_pixel_difference(const df_file_load_result* a,
                                                                const df_file_load_result* b)
{
	const ld_size scale_hint = {1024 * 4, 1024 * 4};
	const df_image* s1 = df_file_load_result_to_surface(a, scale_hint, false, NULL, 0, DF_DECODE_INTENT_DISPLAY);
	const df_image* s2 = df_file_load_result_to_surface(b, scale_hint, false, NULL, 0, DF_DECODE_INTENT_DISPLAY);
	draw_pixel_difference diff = DRAW_DIFFERENCE_UNKNOWN;
	if (s1 != NULL && s2 != NULL)
	{
		const dd_image_view v1 = df_image_view(s1);
		const dd_image_view v2 = df_image_view(s2);
		diff = draw_surface_pixel_difference(&v1, &v2);
	}
	df_image_release(s1);
	df_image_release(s2);
	return diff;
}

/* ---- File type lookup & media header rules ------------------------------------------------------------------- */

static bool is_transport_stream_extension(dd_string ext)
{
	if (ext.len > 0 && ext.p[0] == '.')
	{
		ext = dd_string_make(ext.p + 1, ext.len - 1);
	}
	return df_text_ieq(ext, df_cs("ts")) || df_text_ieq(ext, df_cs("m2t")) || df_text_ieq(ext, df_cs("m2ts")) ||
	       df_text_ieq(ext, df_cs("mts"));
}

bool df_files_has_media_header_rule(dd_string extension)
{
	return is_transport_stream_extension(extension);
}

bool df_files_media_header_matches(dd_string extension, dd_view_u8 header)
{
	if (is_transport_stream_extension(extension))
	{
		return lf_identify(header) == LF_FILE_TYPE_MPEG_TS;
	}
	return true;
}

df_file_type_ref df_files_file_type_from_name(dd_string name)
{
	df_load_file_types();
	if (name.len > 0)
	{
		dd_string ext = sys_path_extension(sys_path_file_name(name));
		if (ext.len > 0)
		{
			if (ext.p[0] == '.')
			{
				ext = dd_string_make(ext.p + 1, ext.len - 1);
			}
			uint64_t idx = 0;
			if (ext.len > 0 && df_hash_get(&state.types_by_name, df_hash_string_nocase(ext), &idx) &&
			    (size_t)idx < state.type_count)
			{
				return &state.types[(size_t)idx];
			}
			if (df_hash_get(&state.types_by_name, df_hash_string_nocase(name), &idx) && (size_t)idx < state.type_count)
			{
				return &state.types[(size_t)idx];
			}
		}
	}
	return &df_file_type_other;
}

/* ---- Quad and image edits ------------------------------------------------------------------------------------ */

static double deg_to_rad(double deg)
{
	return deg * 3.14159265358979323846 / 180.0;
}

static double rad_to_deg(double rad)
{
	return rad * 180.0 / 3.14159265358979323846;
}

df_quadd df_quadd_from_size(ld_size size)
{
	df_quadd q;
	q.points[0] = (df_pointd){0.0, 0.0};
	q.points[1] = (df_pointd){(double)size.width, 0.0};
	q.points[2] = (df_pointd){(double)size.width, (double)size.height};
	q.points[3] = (df_pointd){0.0, (double)size.height};
	return q;
}

bool df_quadd_is_empty(df_quadd q)
{
	for (size_t i = 0; i < 4; i++)
	{
		if (q.points[i].x != 0.0 || q.points[i].y != 0.0)
		{
			return false;
		}
	}
	return true;
}

bool df_quadd_eq(df_quadd a, df_quadd b)
{
	for (size_t i = 0; i < 4; i++)
	{
		if (a.points[i].x != b.points[i].x || a.points[i].y != b.points[i].y)
		{
			return false;
		}
	}
	return true;
}

double df_quadd_angle(df_quadd q)
{
	const double dx = q.points[1].x - q.points[0].x;
	const double dy = q.points[1].y - q.points[0].y;
	if (dx == 0.0 && dy == 0.0)
	{
		return 0.0;
	}
	return rad_to_deg(atan2(dy, dx));
}

bool df_quadd_has_point(df_quadd q, df_pointd p)
{
	for (size_t i = 0; i < 4; i++)
	{
		if (fabs(q.points[i].x - p.x) < 1e-6 && fabs(q.points[i].y - p.y) < 1e-6)
		{
			return true;
		}
	}
	return false;
}

df_pointd df_quadd_center_point(df_quadd q)
{
	df_pointd c = {0.0, 0.0};
	for (size_t i = 0; i < 4; i++)
	{
		c.x += q.points[i].x;
		c.y += q.points[i].y;
	}
	c.x *= 0.25;
	c.y *= 0.25;
	return c;
}

df_rectd df_quadd_bounding_rect(df_quadd q)
{
	double min_x = q.points[0].x;
	double max_x = q.points[0].x;
	double min_y = q.points[0].y;
	double max_y = q.points[0].y;
	for (size_t i = 1; i < 4; i++)
	{
		if (q.points[i].x < min_x) min_x = q.points[i].x;
		if (q.points[i].x > max_x) max_x = q.points[i].x;
		if (q.points[i].y < min_y) min_y = q.points[i].y;
		if (q.points[i].y > max_y) max_y = q.points[i].y;
	}
	return (df_rectd){min_x, min_y, max_x - min_x, max_y - min_y};
}

df_quadd df_quadd_rotate(df_quadd q, double angle, df_pointd center)
{
	const double r = deg_to_rad(angle);
	const double s = sin(r);
	const double c = cos(r);
	df_quadd res;
	for (size_t i = 0; i < 4; i++)
	{
		const double dx = q.points[i].x - center.x;
		const double dy = q.points[i].y - center.y;
		res.points[i].x = center.x + dx * c - dy * s;
		res.points[i].y = center.y + dx * s + dy * c;
	}
	return res;
}

df_quadd df_quadd_crop(df_quadd q, df_rectd bounds)
{
	const double right = bounds.x + bounds.width;
	const double bottom = bounds.y + bounds.height;
	const double angle = df_quadd_angle(q);
	const double rem = fabs(fmod(angle, 90.0));
	if (rem > 1e-6 && fabs(rem - 90.0) > 1e-6)
	{
		const df_pointd center = df_quadd_center_point(q);
		double scale = 1.0;
		for (size_t i = 0; i < 4; i++)
		{
			const double dx = q.points[i].x - center.x;
			const double dy = q.points[i].y - center.y;
			if (dx > 1e-12)
			{
				const double s = (right - center.x) / dx;
				if (s < scale) scale = s;
			}
			else if (dx < -1e-12)
			{
				const double s = (bounds.x - center.x) / dx;
				if (s < scale) scale = s;
			}
			if (dy > 1e-12)
			{
				const double s = (bottom - center.y) / dy;
				if (s < scale) scale = s;
			}
			else if (dy < -1e-12)
			{
				const double s = (bounds.y - center.y) / dy;
				if (s < scale) scale = s;
			}
		}
		if (scale < 0.0) scale = 0.0;
		df_quadd res;
		for (size_t i = 0; i < 4; i++)
		{
			res.points[i].x = center.x + (q.points[i].x - center.x) * scale;
			res.points[i].y = center.y + (q.points[i].y - center.y) * scale;
		}
		return res;
	}

	df_quadd res = q;
	for (size_t i = 0; i < 4; i++)
	{
		res.points[i].x = df_clamp_f64(res.points[i].x, bounds.x, right);
		res.points[i].y = df_clamp_f64(res.points[i].y, bounds.y, bottom);
	}
	return res;
}

df_quadd df_quadd_transform(df_quadd q, draw_simple_transform t)
{
	const df_pointd* p = q.points;
	switch (t)
	{
	case DRAW_SIMPLE_NONE: return q;
	case DRAW_SIMPLE_FLIP_H: return (df_quadd){{p[1], p[0], p[3], p[2]}};
	case DRAW_SIMPLE_ROT_180: return (df_quadd){{p[2], p[3], p[0], p[1]}};
	case DRAW_SIMPLE_FLIP_V: return (df_quadd){{p[3], p[2], p[1], p[0]}};
	case DRAW_SIMPLE_TRANSPOSE: return (df_quadd){{p[0], p[3], p[2], p[1]}};
	case DRAW_SIMPLE_ROT_90: return (df_quadd){{p[3], p[0], p[1], p[2]}};
	case DRAW_SIMPLE_TRANSVERSE: return (df_quadd){{p[2], p[1], p[0], p[3]}};
	case DRAW_SIMPLE_ROT_270: return (df_quadd){{p[1], p[2], p[3], p[0]}};
	}
	return q;
}

void df_image_edits_init(df_image_edits* e)
{
	memset(e, 0, sizeof *e);
}

void df_image_edits_clear(df_image_edits* e)
{
	memset(e, 0, sizeof *e);
}

bool df_image_edits_eq(const df_image_edits* a, const df_image_edits* b)
{
	return df_quadd_eq(a->crop, b->crop) && a->scale.width == b->scale.width && a->scale.height == b->scale.height &&
	       a->brightness == b->brightness && a->contrast == b->contrast && a->darks == b->darks &&
	       a->vibrance == b->vibrance && a->lights == b->lights && a->midtones == b->midtones &&
	       a->saturation == b->saturation && a->perspective_horizontal == b->perspective_horizontal &&
	       a->perspective_vertical == b->perspective_vertical && a->temperature == b->temperature && a->tint == b->tint;
}

bool df_image_edits_has_changes(const df_image_edits* e, ld_size image_extent)
{
	return e->scale.width != 0 || e->scale.height != 0 || df_image_edits_has_crop(e, image_extent) ||
	       df_image_edits_has_rotation(e) || df_image_edits_has_perspective(e) || df_image_edits_has_color_changes(e);
}

bool df_image_edits_is_empty(const df_image_edits* e)
{
	return !(e->scale.width != 0 || e->scale.height != 0 || df_image_edits_has_crop_bounds(e) ||
	         df_image_edits_has_rotation(e) || df_image_edits_has_perspective(e) ||
	         df_image_edits_has_color_changes(e));
}

df_quadd df_image_edits_perspective_bounds(const df_image_edits* e, ld_size size)
{
	const df_quadd cb = df_image_edits_crop_bounds(e, size);
	const double display_angle = deg_to_rad(-df_quadd_angle(cb));
	const double angle_sin = sin(display_angle);
	const double angle_cos = cos(display_angle);
	const double horizontal = e->perspective_horizontal * angle_cos - e->perspective_vertical * angle_sin;
	const double vertical = e->perspective_horizontal * angle_sin + e->perspective_vertical * angle_cos;
	const df_quadd source = df_quadd_from_size(size);
	df_quadd result = {0};

	for (size_t index = 0; index < 4; ++index)
	{
		const df_pointd point = source.points[index];
		const double normalized_x = point.x / (double)size.width - 0.5;
		const double normalized_y = point.y / (double)size.height - 0.5;
		const double denominator = 1.0 - horizontal * normalized_x - vertical * normalized_y;
		result.points[index] = (df_pointd){(0.5 + normalized_x / denominator) * (double)size.width,
		                                   (0.5 + normalized_y / denominator) * (double)size.height};
	}

	return result;
}

df_quadd df_image_edits_effective_crop_bounds(const df_image_edits* e, ld_size size)
{
	const df_quadd selection = df_image_edits_crop_bounds(e, size);
	if (!df_image_edits_has_perspective(e))
	{
		return df_quadd_crop(selection, (df_rectd){0.0, 0.0, (double)size.width, (double)size.height});
	}

	const double angle = df_quadd_angle(selection);
	const df_pointd center = df_quadd_center_point(df_quadd_from_size(size));
	const df_quadd valid = df_quadd_rotate(df_image_edits_perspective_bounds(e, size), -angle, center);
	const df_quadd selected = df_quadd_rotate(selection, -angle, center);
	const df_rectd valid_bounds = df_quadd_bounding_rect(valid);
	const df_rectd selected_bounds = df_quadd_bounding_rect(selected);
	const double valid_bottom = valid_bounds.y + valid_bounds.height;
	const double selected_bottom = selected_bounds.y + selected_bounds.height;
	const double scan_top = valid_bounds.y > selected_bounds.y ? valid_bounds.y : selected_bounds.y;
	const double scan_bottom = valid_bottom < selected_bottom ? valid_bottom : selected_bottom;

	enum
	{
		STEPS = 128
	};
	double left[STEPS + 1];
	double right[STEPS + 1];
	const df_quadd* polygons[2] = {&valid, &selected};

	for (int32_t step = 0; step <= STEPS; ++step)
	{
		const double y = scan_top + (scan_bottom - scan_top) * (double)step / (double)STEPS;
		left[step] = -DBL_MAX;
		right[step] = DBL_MAX;

		for (size_t p_idx = 0; p_idx < 2; ++p_idx)
		{
			const df_quadd* polygon = polygons[p_idx];
			double polygon_left = DBL_MAX;
			double polygon_right = -DBL_MAX;

			for (size_t edge = 0; edge < 4; ++edge)
			{
				const df_pointd start = polygon->points[edge];
				const df_pointd end = polygon->points[(edge + 1) % 4];
				const double min_y = start.y < end.y ? start.y : end.y;
				const double max_y = start.y > end.y ? start.y : end.y;
				if (y < min_y || y > max_y || fabs(start.y - end.y) < 1e-9)
				{
					continue;
				}
				const double x = start.x + (y - start.y) * (end.x - start.x) / (end.y - start.y);
				if (x < polygon_left) polygon_left = x;
				if (x > polygon_right) polygon_right = x;
			}

			if (polygon_left > left[step]) left[step] = polygon_left;
			if (polygon_right < right[step]) right[step] = polygon_right;
		}
	}

	df_rectd largest = {0};
	double largest_area = 0.0;
	for (int32_t top = 0; top < STEPS; ++top)
	{
		double max_left = left[top];
		double min_right = right[top];
		for (int32_t bottom = top + 1; bottom <= STEPS; ++bottom)
		{
			if (left[bottom] > max_left) max_left = left[bottom];
			if (right[bottom] < min_right) min_right = right[bottom];
			const double y1 = scan_top + (scan_bottom - scan_top) * (double)top / (double)STEPS;
			const double y2 = scan_top + (scan_bottom - scan_top) * (double)bottom / (double)STEPS;
			const double w = min_right - max_left;
			const double area = (w > 0.0 ? w : 0.0) * (y2 - y1);
			if (area > largest_area)
			{
				largest_area = area;
				largest = (df_rectd){max_left, y1, w, y2 - y1};
			}
		}
	}

	df_quadd lq;
	lq.points[0] = (df_pointd){largest.x, largest.y};
	lq.points[1] = (df_pointd){largest.x + largest.width, largest.y};
	lq.points[2] = (df_pointd){largest.x + largest.width, largest.y + largest.height};
	lq.points[3] = (df_pointd){largest.x, largest.y + largest.height};
	return df_quadd_rotate(lq, angle, center);
}

bool df_image_edits_has_crop(const df_image_edits* e, ld_size image_extent)
{
	if (df_quadd_is_empty(e->crop))
	{
		return false;
	}
	const df_quadd bounds = df_quadd_from_size(image_extent);
	return !df_quadd_has_point(e->crop, bounds.points[0]) || !df_quadd_has_point(e->crop, bounds.points[1]) ||
	       !df_quadd_has_point(e->crop, bounds.points[2]) || !df_quadd_has_point(e->crop, bounds.points[3]);
}

bool df_image_edits_is_no_loss(const df_image_edits* e, ld_size image_extent)
{
	return !df_image_edits_has_crop(e, image_extent) && !df_image_edits_has_scale(e) &&
	       !df_image_edits_has_perspective(e) && !df_image_edits_has_color_changes(e);
}

/* ---- Save / format / type predicates ------------------------------------------------------------------------- */

bool df_files_can_save_extension(dd_string ext)
{
	static const dd_string exts[] = {DD_STR(".jpg"), DD_STR(".jpeg"), DD_STR(".jpe"), DD_STR(".png"), DD_STR(".webp"),
	                                 DD_STR(".jxl"), DD_STR(".avif"), DD_STR("jpg"),  DD_STR("jpeg"), DD_STR("jpe"),
	                                 DD_STR("png"),  DD_STR("webp"),  DD_STR("jxl"),  DD_STR("avif")};
	for (size_t i = 0; i < sizeof exts / sizeof exts[0]; i++)
	{
		if (df_text_ieq(ext, exts[i]))
		{
			return true;
		}
	}
	return false;
}

bool df_files_can_save(dd_string path)
{
	return df_files_can_save_extension(sys_path_extension(path));
}

pf_file_filters df_files_picture_save_filters(pf_file_filter out[5])
{
	out[0] = (pf_file_filter){df_tt(DF_T_JPEG_BEST), df_cs("*.jpg;*.jpe;*.jpeg")};
	out[1] = (pf_file_filter){df_tt(DF_T_PNG_BEST), df_cs("*.png")};
	out[2] = (pf_file_filter){df_tt(DF_T_WEBP_BEST), df_cs("*.webp")};
	out[3] = (pf_file_filter){df_tt(DF_T_JXL_BEST), df_cs("*.jxl")};
	out[4] = (pf_file_filter){df_tt(DF_T_AVIF_BEST), df_cs("*.avif")};
	pf_file_filters f = {out, 5};
	return f;
}

bool df_files_can_turn(dd_string path)
{
	if (df_files_can_save(path) && df_file_type_can_edit_photo(df_files_file_type_from_name(path)))
	{
		return true;
	}
	const lf_file_format fmt = lf_file_type_info_of(lf_file_type_from_extension(sys_path_extension(path)))
	                               ->update_format;
	return fmt == LF_FILE_FORMAT_HEIF || fmt == LF_FILE_FORMAT_JXL;
}

bool df_files_is_raw(dd_string name_or_path)
{
	return df_file_type_has_trait(df_files_file_type_from_name(name_or_path), DF_FILE_TRAIT_RAW);
}

bool df_files_is_jpeg(dd_string name_or_path)
{
	const dd_string ext = sys_path_extension(name_or_path);
	return df_text_ieq(ext, df_cs(".jpg")) || df_text_ieq(ext, df_cs(".jpeg")) || df_text_ieq(ext, df_cs(".jpe"));
}

/* ---- df_files lifecycle & encoding/decoding ------------------------------------------------------------------ */

dd_status df_files_init(df_files* self)
{
	memset(self, 0, sizeof *self);
	dd_status st = lf_jpeg_transformer_create(df_alloc(), &self->jpeg_transformer);
	if (st != DD_OK)
	{
		df_files_free(self);
		return st;
	}
	st = lf_jpeg_encoder_create(df_alloc(), &self->jpeg_encoder);
	if (st != DD_OK)
	{
		df_files_free(self);
		return st;
	}
	st = lf_decoder_create(df_alloc(), &self->decoder);
	if (st != DD_OK)
	{
		df_files_free(self);
		return st;
	}
	return DD_OK;
}

void df_files_free(df_files* self)
{
	if (self->scaler != NULL)
	{
		df_av_scaler_destroy(self->scaler);
		self->scaler = NULL;
	}
	if (self->decoder != NULL)
	{
		lf_decoder_destroy(self->decoder, df_alloc());
		self->decoder = NULL;
	}
	if (self->jpeg_encoder != NULL)
	{
		lf_jpeg_encoder_destroy(self->jpeg_encoder, df_alloc());
		self->jpeg_encoder = NULL;
	}
	if (self->jpeg_transformer != NULL)
	{
		lf_jpeg_transformer_destroy(self->jpeg_transformer, df_alloc());
		self->jpeg_transformer = NULL;
	}
}

struct df_av_scaler* df_files_scaler(df_files* self)
{
	if (self->scaler == NULL)
	{
		self->scaler = df_av_scaler_create();
	}
	return self->scaler;
}

const df_encoded_image* df_files_surface_to_image(df_files* self, const df_image* surface_in,
                                                  const lf_embedded_metadata* metadata,
                                                  const df_file_encode_params* params, df_image_format format,
                                                  dd_error* error)
{
	if (error != NULL)
	{
		memset(error, 0, sizeof *error);
	}
	if (surface_in == NULL || !draw_pixel_is_packed(surface_in->pixels.format))
	{
		return NULL;
	}
	const df_file_encode_params defaults = df_file_encode_params_default();
	if (params == NULL)
	{
		params = &defaults;
	}
	const bool has_alpha = surface_in->pixels.format == DD_PIXEL_BGRA8;

	if (format == DF_IMAGE_FORMAT_PNG || (format == DF_IMAGE_FORMAT_UNKNOWN && has_alpha))
	{
		return df_save_png(surface_in, metadata, NULL, error);
	}
	if (format == DF_IMAGE_FORMAT_WEBP)
	{
		return df_save_webp(surface_in, metadata, params, error);
	}
	if (format == DF_IMAGE_FORMAT_JXL)
	{
		return df_save_jxl(surface_in, metadata, params, DD_ORIENTATION_NONE, error);
	}
	if (format == DF_IMAGE_FORMAT_AVIF)
	{
		return df_save_avif(surface_in, metadata, params, DD_ORIENTATION_NONE, error);
	}
	return df_save_jpeg(surface_in, metadata, params, self->jpeg_encoder, error);
}

const df_encoded_image* df_files_surface_to_thumbnail(df_files* self, const df_image* surface_in)
{
	if (surface_in == NULL)
	{
		return NULL;
	}

	df_file_encode_params params = df_file_encode_params_default();
	params.jpeg_save_quality = DF_THUMBNAIL_QUALITY;
	params.webp_quality = DF_THUMBNAIL_WEBP_QUALITY;
	params.webp_lossy_alpha = true;
	params.webp_fast = true;

	const lf_embedded_metadata none = {0};
	const df_encoded_image* result = df_save_webp(surface_in, &none, &params, NULL);

	if (df_encoded_image_is_empty(result) && !draw_pixel_is_packed(surface_in->pixels.format))
	{
		df_encoded_image_release(result);
		result = NULL;
		df_image* packed = NULL;
		if (df_av_scaler_convert_yuv_surface(df_files_scaler(self), surface_in, NULL, DD_YUV_DEFAULT, DD_CHROMA_CENTRE,
		                                     &packed) &&
		    packed != NULL)
		{
			result = df_save_webp(packed, &none, &params, NULL);
			if (df_encoded_image_is_empty(result))
			{
				df_encoded_image_release(result);
				result = df_files_surface_to_image(self, packed, &none, &params, DF_IMAGE_FORMAT_UNKNOWN, NULL);
			}
			df_image_release(packed);
		}
		return result;
	}

	if (df_encoded_image_is_empty(result))
	{
		df_encoded_image_release(result);
		result = df_files_surface_to_image(self, surface_in, &none, &params, DF_IMAGE_FORMAT_UNKNOWN, NULL);
	}
	return result;
}

static int32_t scale_index(int32_t index, int32_t count, int32_t divisor)
{
	return (int32_t)((int64_t)index * count / divisor);
}

static void nv12_area_downscale(const dd_image_view* src, dd_image_slice* dst)
{
	const int32_t sw = src->width;
	const int32_t sh = src->height;
	const int32_t dw = dst->width;
	const int32_t dh = dst->height;

	const uint8_t* sy_base = src->pixels;
	uint8_t* dy_base = dst->pixels;
	const size_t sy_stride = (size_t)src->stride;
	const size_t dy_stride = (size_t)dst->stride;
	for (int32_t dy = 0; dy < dh; ++dy)
	{
		const int32_t sy0 = scale_index(dy, sh, dh);
		int32_t sy1 = scale_index(dy + 1, sh, dh);
		if (sy1 <= sy0) sy1 = sy0 + 1;
		uint8_t* dy_row = dy_base + (size_t)dy * dy_stride;
		for (int32_t dx = 0; dx < dw; ++dx)
		{
			const int32_t sx0 = scale_index(dx, sw, dw);
			int32_t sx1 = scale_index(dx + 1, sw, dw);
			if (sx1 <= sx0) sx1 = sx0 + 1;
			uint32_t sum = 0;
			uint32_t count = 0;
			for (int32_t sy = sy0; sy < sy1; ++sy)
			{
				const uint8_t* sy_row = sy_base + (size_t)sy * sy_stride;
				for (int32_t sx = sx0; sx < sx1; ++sx)
				{
					sum += sy_row[sx];
					++count;
				}
			}
			// NOLINTNEXTLINE(clang-analyzer-core.DivideZero): the bounds above make sy1 > sy0 and sx1 > sx0, so count is at least 1
			dy_row[dx] = (uint8_t)((sum + count / 2u) / count);
		}
	}

	const int32_t suw = sw / 2;
	const int32_t suh = sh / 2;
	const int32_t duw = dw / 2;
	const int32_t duh = dh / 2;
	const uint8_t* suv_base = src->chroma != NULL ? src->chroma : src->pixels + (size_t)sh * sy_stride;
	const size_t suv_stride = src->chroma != NULL ? (size_t)src->chroma_stride : sy_stride;
	uint8_t* duv_base = dst->chroma != NULL ? dst->chroma : dst->pixels + (size_t)dh * dy_stride;
	const size_t duv_stride = dst->chroma != NULL ? (size_t)dst->chroma_stride : dy_stride;

	for (int32_t dy = 0; dy < duh; ++dy)
	{
		const int32_t sy0 = scale_index(dy, suh, duh);
		int32_t sy1 = scale_index(dy + 1, suh, duh);
		if (sy1 <= sy0) sy1 = sy0 + 1;
		uint8_t* duv_row = duv_base + (size_t)dy * duv_stride;
		for (int32_t dx = 0; dx < duw; ++dx)
		{
			const int32_t sx0 = scale_index(dx, suw, duw);
			int32_t sx1 = scale_index(dx + 1, suw, duw);
			if (sx1 <= sx0) sx1 = sx0 + 1;
			uint32_t sum_u = 0;
			uint32_t sum_v = 0;
			uint32_t count = 0;
			for (int32_t sy = sy0; sy < sy1; ++sy)
			{
				const uint8_t* suv_row = suv_base + (size_t)sy * suv_stride;
				for (int32_t sx = sx0; sx < sx1; ++sx)
				{
					sum_u += suv_row[sx * 2];
					sum_v += suv_row[sx * 2 + 1];
					++count;
				}
			}
			// NOLINTNEXTLINE(clang-analyzer-core.DivideZero): the bounds above make sy1 > sy0 and sx1 > sx0, so count is at least 1
			duv_row[dx * 2] = (uint8_t)((sum_u + count / 2u) / count);
			duv_row[dx * 2 + 1] = (uint8_t)((sum_v + count / 2u) / count);
		}
	}
}

static df_image* resize_surface_to_fit(df_files* self, const df_image* surface_in, ld_size ceiling)
{
	if (ld_size_is_empty(ceiling))
	{
		return NULL;
	}

	const ld_size src_dims = {surface_in->pixels.width, surface_in->pixels.height};
	ld_size fitted = draw_scale_dimensions_to_size(src_dims, ceiling, true);
	if (surface_in->pixels.format == DD_PIXEL_NV12)
	{
		fitted.width = df_max_i32(2, fitted.width & ~1);
		fitted.height = df_max_i32(2, fitted.height & ~1);
	}

	if (fitted.width == src_dims.width && fitted.height == src_dims.height)
	{
		return NULL;
	}

	df_image* reduced = df_image_create(surface_in->pixels.format, fitted.width, fitted.height);
	if (reduced != NULL)
	{
		reduced->orientation = surface_in->orientation;
		reduced->limited_range = surface_in->limited_range;
		reduced->timestamp = surface_in->timestamp;
		if (surface_in->pixels.format == DD_PIXEL_NV12 && fitted.width <= src_dims.width &&
		    fitted.height <= src_dims.height && (fitted.width & 1) == 0 && (fitted.height & 1) == 0)
		{
			const dd_image_view sv = df_image_view(surface_in);
			nv12_area_downscale(&sv, &reduced->pixels);
			return reduced;
		}
		dd_arena scratch;
		dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
		const dd_status st = draw_surface_area_downscale(df_image_view(surface_in), &scratch, reduced->pixels);
		dd_arena_free(&scratch);
		if (st == DD_OK)
		{
			return reduced;
		}
		df_image_release(reduced);
	}

	df_image* converted = NULL;
	if (df_av_scaler_scale_surface(df_files_scaler(self), surface_in, &converted, fitted, true) && converted != NULL)
	{
		return converted;
	}

	return NULL;
}

const df_image* df_files_fit_within(df_files* self, const df_image* surface_in, ld_size ceiling)
{
	if (surface_in == NULL)
	{
		return NULL;
	}
	df_image* resized = resize_surface_to_fit(self, surface_in, ceiling);
	return resized != NULL ? resized : df_image_retain(surface_in);
}

df_image* df_files_fit_owned(df_files* self, df_image* decoded, ld_size ceiling)
{
	if (decoded == NULL)
	{
		return NULL;
	}
	df_image* resized = resize_surface_to_fit(self, decoded, ceiling);
	if (resized != NULL)
	{
		df_image_release(decoded);
		return resized;
	}
	return decoded;
}

draw_pixel_difference df_files_pixel_difference(df_files* self, const df_encoded_image* expected,
                                                const df_encoded_image* actual)
{
	if (!df_encoded_image_is_empty(expected) || !df_encoded_image_is_empty(actual))
	{
		df_image* s1 = df_files_image_to_surface(self, expected, (ld_size){0, 0}, false, NULL, 0,
		                                         DF_DECODE_INTENT_DISPLAY);
		df_image* s2 = df_files_image_to_surface(self, actual, (ld_size){0, 0}, false, NULL, 0,
		                                         DF_DECODE_INTENT_DISPLAY);
		draw_pixel_difference diff = DRAW_DIFFERENCE_UNKNOWN;
		if (s1 != NULL && s2 != NULL)
		{
			const dd_image_view v1 = df_image_view(s1);
			const dd_image_view v2 = df_image_view(s2);
			diff = draw_surface_pixel_difference(&v1, &v2);
		}
		df_image_release(s1);
		df_image_release(s2);
		return diff;
	}
	return DRAW_DIFFERENCE_UNKNOWN;
}

/* ---- JPEG decode & decode budget ----------------------------------------------------------------------------- */

typedef struct df_jpeg_surface_sink
{
	bool has_orientation_override;
	dd_orientation orientation_override;
	const df_cancel* cancel;
	uint32_t cancel_gen;
	df_image* surface;
} df_jpeg_surface_sink;

static dd_image_slice jpeg_sink_allocate(void* ctx, const lf_frame_info* frame)
{
	df_jpeg_surface_sink* self = (df_jpeg_surface_sink*)ctx;
	const int64_t scale = (int64_t)frame->scale_denominator;
	const int64_t scaled_output_bytes = (int64_t)frame->source_width * (int64_t)frame->source_height * 4 /
	                                    (scale * scale);
	const int64_t decode_bytes = scaled_output_bytes + (int64_t)frame->working_bytes;
	const int64_t max_bytes = df_render_max_decode_bytes();

	if (decode_bytes > max_bytes)
	{
		char msg[256];
		snprintf(msg, sizeof msg, "decode of %" PRIu32 " x %" PRIu32 " needs %" PRId64 ", over the %" PRId64 " budget",
		         frame->source_width, frame->source_height, decode_bytes, max_bytes);
		df_log(df_cs("df_files_decode_jpeg"), df_cs(msg));
		dd_image_slice empty = {0};
		return empty;
	}

	const dd_orientation orientation = self->has_orientation_override ? self->orientation_override : frame->orientation;
	const dd_pixel_format fmt = (frame->format == DD_PIXEL_NV12) ? DD_PIXEL_NV12 : DD_PIXEL_BGRX8;
	df_image* s = df_image_create(fmt, (int32_t)frame->width, (int32_t)frame->height);
	if (s == NULL)
	{
		dd_image_slice empty = {0};
		return empty;
	}
	s->orientation = orientation;
	if (fmt == DD_PIXEL_NV12)
	{
		s->limited_range = false;
	}
	self->surface = s;
	return s->pixels;
}

static bool jpeg_sink_cancelled(void* ctx)
{
	const df_jpeg_surface_sink* self = (const df_jpeg_surface_sink*)ctx;
	return self->cancel != NULL && df_cancelled(self->cancel, self->cancel_gen);
}

df_image* df_files_decode_jpeg(df_files* self, dd_view_u8 data, ld_size target_extent, bool can_use_yuv,
                               bool has_orientation_override, dd_orientation orientation_override, bool* is_yuv,
                               const df_cancel* cancel, uint32_t cancel_gen, df_decode_intent intent,
                               bool fit_within_target)
{
	*is_yuv = false;
	if (data.len == 0 || data.p == NULL)
	{
		return NULL;
	}

	dd_view_file vf = {data};
	const dd_file_reader reader = dd_view_file_reader(&vf);

	df_jpeg_surface_sink sink_state = {0};
	sink_state.has_orientation_override = has_orientation_override;
	sink_state.orientation_override = orientation_override;
	sink_state.cancel = cancel;
	sink_state.cancel_gen = cancel_gen;

	lf_image_sink sink = {0};
	sink.ctx = &sink_state;
	sink.allocate = jpeg_sink_allocate;
	sink.cancelled = jpeg_sink_cancelled;

	lf_decode_options options = lf_decode_options_default();
	options.target_width = (uint32_t)df_max_i32(0, target_extent.width);
	options.target_height = (uint32_t)df_max_i32(0, target_extent.height);
	options.fit_within_target = fit_within_target;
	options.allow_nv12 = can_use_yuv;
	options.smooth_chroma = (intent != DF_DECODE_INTENT_THUMBNAIL);
	options.map_to_srgb = (intent != DF_DECODE_INTENT_EDIT);

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
	lf_decode_outcome outcome = {0};
	dd_error error = {0};
	const dd_status st = lf_decoder_decode(self->decoder, &reader, &options, df_alloc(), &scratch, &sink, &outcome,
	                                       &error);
	dd_arena_free(&scratch);

	if (st != DD_OK)
	{
		if (error.text[0] != '\0')
		{
			df_log(df_cs("df_files_decode_jpeg"), df_cs(error.text));
		}
		df_image_release(sink_state.surface);
		return NULL;
	}

	*is_yuv = (outcome.frame.format == DD_PIXEL_NV12);
	return sink_state.surface;
}

df_image* df_files_test_decode_jpeg(df_files* ff, dd_view_u8 data, ld_size target_extent, bool can_use_yuv,
                                    df_decode_intent intent, bool* is_yuv)
{
	return df_files_decode_jpeg(ff, data, target_extent, can_use_yuv, false, DD_ORIENTATION_NONE, is_yuv, NULL, 0,
	                            intent, false);
}

int64_t df_render_max_decode_bytes(void)
{
	sys_mutex_lock_shared(&state.max_decode_bytes_lock);
	const int64_t v = state.max_decode_bytes_set ? state.max_decode_bytes : (INT64_C(512) * 1024 * 1024);
	sys_mutex_unlock_shared(&state.max_decode_bytes_lock);
	return v;
}

void df_render_set_max_decode_bytes(int64_t bytes)
{
	sys_mutex_lock_exclusive(&state.max_decode_bytes_lock);
	state.max_decode_bytes = bytes;
	state.max_decode_bytes_set = true;
	sys_mutex_unlock_exclusive(&state.max_decode_bytes_lock);
}

int64_t df_files_estimate_decode_bytes(ld_size source_dimensions, int32_t bytes_per_pixel)
{
	return (int64_t)source_dimensions.width * (int64_t)source_dimensions.height * (int64_t)bytes_per_pixel;
}

int64_t df_files_estimate_decode_bytes_image(const df_encoded_image* image, ld_size scale_hint)
{
	if (df_encoded_image_is_empty(image))
	{
		return 0;
	}
	const ld_size dims = image->dimensions;
	int64_t pixels = (int64_t)dims.width * (int64_t)dims.height;
	if (image->format == DF_IMAGE_FORMAT_JPEG)
	{
		const int32_t factor = draw_calc_scale_down_factor(dims, scale_hint);
		pixels /= (int64_t)factor * (int64_t)factor;
	}
	return pixels * 4;
}

bool df_files_exceeds_decode_budget(ld_size source_dimensions, int32_t bytes_per_pixel)
{
	return df_files_estimate_decode_bytes(source_dimensions, bytes_per_pixel) > df_render_max_decode_bytes();
}

bool df_files_exceeds_decode_budget_image(const df_encoded_image* image, ld_size scale_hint)
{
	return df_files_estimate_decode_bytes_image(image, scale_hint) > df_render_max_decode_bytes();
}

bool df_reject_over_budget_source(df_load_diagnostic* diagnostic, ld_size source_dimensions, dd_string format,
                                  int32_t bytes_per_pixel)
{
	if (diagnostic != NULL)
	{
		diagnostic->source_dimensions = source_dimensions;
	}
	const int64_t bytes = df_files_estimate_decode_bytes(source_dimensions, bytes_per_pixel);
	const int64_t max_bytes = df_render_max_decode_bytes();
	if (bytes <= max_bytes)
	{
		return false;
	}
	if (diagnostic != NULL)
	{
		diagnostic->over_budget = true;
	}
	char msg[256];
	snprintf(msg, sizeof msg, "%.*s %" PRId32 " x %" PRId32 " needs %" PRId64 " to decode, over the %" PRId64 " budget",
	         (int)format.len, (const char*)format.p, source_dimensions.width, source_dimensions.height, bytes,
	         max_bytes);
	df_log(df_cs("df_reject_over_budget_source"), df_cs(msg));
	return true;
}

df_image* df_files_image_to_surface(df_files* self, const df_encoded_image* image, ld_size target_extent,
                                    bool can_use_yuv, const df_cancel* cancel, uint32_t cancel_gen,
                                    df_decode_intent intent)
{
	if (df_encoded_image_is_empty(image))
	{
		return NULL;
	}

	const int64_t max_bytes = df_render_max_decode_bytes();
	if (df_files_exceeds_decode_budget_image(image, target_extent))
	{
		char msg[256];
		snprintf(msg, sizeof msg, "decode of %" PRId32 " x %" PRId32 " needs %" PRId64 ", over the %" PRId64 " budget",
		         image->dimensions.width, image->dimensions.height,
		         df_files_estimate_decode_bytes_image(image, target_extent), max_bytes);
		df_log(df_cs("df_files_image_to_surface"), df_cs(msg));
		return NULL;
	}

	df_file_counters* perf = df_file_perf();
	file_perf_add_u64(&perf->decodes, 1);
	file_perf_add_u64(&perf->decode_bytes, image->len);
	const uint64_t t0 = df_now_ms();

	df_image* surface_result = NULL;
	const dd_view_u8 data = df_encoded_image_data(image);

	switch (image->format)
	{
	case DF_IMAGE_FORMAT_JPEG:
	{
		bool is_yuv = false;
		df_image* decoded = df_files_decode_jpeg(self, data, target_extent, can_use_yuv, true, image->orientation,
		                                         &is_yuv, cancel, cancel_gen, intent, false);
		if (decoded != NULL)
		{
			if (is_yuv && intent != DF_DECODE_INTENT_THUMBNAIL)
			{
				surface_result = decoded;
			}
			else
			{
				surface_result = df_files_fit_owned(self, decoded, target_extent);
			}
		}
		break;
	}
	case DF_IMAGE_FORMAT_PNG:
	{
		const bool wide = (intent == DF_DECODE_INTENT_EDIT) &&
		                  (df_files_estimate_decode_bytes_image(image, target_extent) * 2 <= max_bytes);
		df_image* loaded = df_load_png(data, wide, NULL, intent != DF_DECODE_INTENT_EDIT);
		surface_result = df_files_fit_owned(self, loaded, target_extent);
		break;
	}
	case DF_IMAGE_FORMAT_WEBP:
	{
		df_image* loaded = df_load_webp(data, can_use_yuv, target_extent, intent != DF_DECODE_INTENT_EDIT);
		surface_result = df_files_fit_owned(self, loaded, target_extent);
		break;
	}
	case DF_IMAGE_FORMAT_JXL:
	{
		df_image* loaded = df_load_jxl(data, NULL, NULL);
		surface_result = df_files_fit_owned(self, loaded, target_extent);
		break;
	}
	case DF_IMAGE_FORMAT_AVIF:
	{
		df_image* loaded = df_load_heif(data, NULL, NULL, intent != DF_DECODE_INTENT_EDIT);
		surface_result = df_files_fit_owned(self, loaded, target_extent);
		break;
	}
	case DF_IMAGE_FORMAT_UNKNOWN: break;
	}

	const uint64_t elapsed_us = (df_now_ms() - t0) * 1000u;
	file_perf_add_u64(&perf->decode_us, elapsed_us);
	df_perf_max_u32(&perf->decode_max_us, (uint32_t)elapsed_us);
	return surface_result;
}

df_image* df_files_bytes_to_surface(df_files* self, dd_view_u8 data, ld_size scale_hint, bool can_use_yuv,
                                    df_decode_intent intent)
{
	df_still_decode_request req = {0};
	req.target_extent = scale_hint;
	req.can_use_yuv = can_use_yuv;
	req.intent = intent;
	return df_files_decode_still(self, data, &req);
}

lf_image_format df_still_format_of(dd_view_u8 head)
{
	return lf_detect_image_format(head);
}

dd_status df_scan_memory(dd_view_u8 bytes, const dd_allocator* alloc, const lf_scan_parts** out, bool* allocated,
                         dd_error* error)
{
	dd_view_file vf = {bytes};
	const dd_file_reader reader = dd_view_file_reader(&vf);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, alloc, 16 * 1024);
	dd_pack pack = {0};
	pack.alloc = alloc;
	const dd_status st = lf_scan_pack(&reader, NULL, &scratch, &pack, out, error);
	*allocated = pack.allocated;
	dd_arena_free(&scratch);
	return st;
}

void df_show_profile_as_srgb(dd_view_u8 file, df_image* pixels)
{
	if (pixels == NULL)
	{
		return;
	}
	const lf_scan_parts* scanned = NULL;
	bool allocated = false;
	dd_error err = {0};
	if (df_scan_memory(file, df_alloc(), &scanned, &allocated, &err) != DD_OK || scanned == NULL)
	{
		return;
	}
	const dd_view_u8 icc = lf_scan_parts_bytes(scanned, LF_PART_ICC);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
	if (lf_icc_maps_to_srgb(icc, &scratch))
	{
		dd_image_view view = {0};
		if (df_libfiles_view(pixels, &view))
		{
			(void)lf_map_icc_to_srgb(&view, icc, &scratch, pixels->pixels, &err);
		}
	}
	dd_arena_free(&scratch);
	if (allocated)
	{
		dd_block_free(&scanned->block, df_alloc());
	}
}

typedef struct df_tiff_sink
{
	df_image* image;
	lf_pixel_rows row;
	uint32_t palette[256];
	uint32_t written;
	uint64_t budget;
	bool failed;
} df_tiff_sink;

static bool tiff_begin(void* ctx, const lf_document_frame* frame)
{
	df_tiff_sink* sink = ctx;
	if (sink->image != NULL || frame->width == 0 || frame->height == 0 || frame->width > INT32_MAX ||
	    frame->height > INT32_MAX || (uint64_t)frame->width * frame->height > sink->budget / 4 ||
	    frame->palette.len > sizeof sink->palette / sizeof sink->palette[0])
	{
		return false;
	}
	sink->image = df_image_create(DD_PIXEL_BGRA8, (int32_t)frame->width, (int32_t)frame->height);
	sink->row.width = frame->width;
	sink->row.height = 1;
	sink->row.storage = frame->storage;
	if (frame->palette.len != 0)
	{
		memcpy(sink->palette, frame->palette.p, frame->palette.len * sizeof(uint32_t));
		sink->row.palette.p = sink->palette;
		sink->row.palette.len = frame->palette.len;
	}
	return sink->image != NULL;
}

static void tiff_row(void* ctx, uint32_t y, dd_view_u8 bytes)
{
	df_tiff_sink* sink = ctx;
	dd_image_slice* pixels = &sink->image->pixels;
	if (y != sink->written || y >= (uint32_t)pixels->height)
	{
		sink->failed = true;
		return;
	}
	sink->row.pixels = bytes;
	sink->row.stride = bytes.len;
	dd_slice_u32 dst = {(uint32_t*)(pixels->pixels + (size_t)y * (size_t)pixels->stride), sink->row.width};
	if (lf_copy_bgra(&sink->row, dst, dst.len, false, NULL) != DD_OK)
	{
		sink->failed = true;
		return;
	}
	++sink->written;
}

static bool tiff_cancelled(void* ctx)
{
	const df_tiff_sink* sink = ctx;
	return sink->failed || (sink->image != NULL && sink->written == (uint32_t)sink->image->pixels.height);
}

/* Keep just the first page. The document reader and the output surface share the decode budget. */
static df_image* decode_tiff_page(dd_view_u8 data)
{
	const int64_t limit = df_render_max_decode_bytes();
	if (limit < 8)
	{
		return NULL;
	}
	df_tiff_sink page = {0};
	page.budget = (uint64_t)limit / 2;
	lf_document_options options = lf_document_options_default();
	if (options.maximum_working_bytes > page.budget)
	{
		options.maximum_working_bytes = page.budget;
	}
	lf_document_sink sink = {0};
	sink.ctx = &page;
	sink.begin_frame = tiff_begin;
	sink.row = tiff_row;
	sink.cancelled = tiff_cancelled;
	dd_view_file vf = {data};
	const dd_file_reader reader = dd_view_file_reader(&vf);
	lf_document_outcome outcome = {0};
	const dd_status status = lf_decode_document(&reader, LF_IMAGE_FORMAT_TIFF, &options, df_alloc(), NULL, &sink,
	                                            &outcome, NULL);
	if ((status != DD_OK && status != DD_CANCELLED) || outcome.info.frames != 1 || page.failed || page.image == NULL ||
	    page.written != (uint32_t)page.image->pixels.height)
	{
		df_image_release(page.image);
		return NULL;
	}
	return page.image;
}

df_image* df_files_decode_still(df_files* self, dd_view_u8 data, const df_still_decode_request* request)
{
	if (data.len == 0 || data.p == NULL)
	{
		return NULL;
	}

	df_image* surface_result = NULL;
	const df_still_format* still = df_find_still_format(df_still_format_of(data));

	if (still != NULL && still->decode != NULL)
	{
		surface_result = still->decode(self, data, request);
	}

	if (surface_result == NULL)
	{
		surface_result = df_av_decode_still(data, request->target_extent, df_string_empty(), NULL);
		if (surface_result == NULL && still != NULL && still->format == LF_IMAGE_FORMAT_TIFF)
		{
			surface_result = df_files_fit_owned(self, decode_tiff_page(data), request->target_extent);
		}
		if (surface_result != NULL && request->intent != DF_DECODE_INTENT_EDIT)
		{
			df_show_profile_as_srgb(data, surface_result);
		}
	}

	return surface_result;
}

/* ---- Perceptual hashing -------------------------------------------------------------------------------------- */

static bool build_phash_gray(const df_image* surface, uint8_t gray[DF_PHASH_PIXELS])
{
	if (surface == NULL)
	{
		return false;
	}
	const dd_pixel_format format = surface->pixels.format;
	if (format != DD_PIXEL_BGRX8 && format != DD_PIXEL_BGRA8)
	{
		return false;
	}

	const int32_t extent = DF_PHASH_EXTENT;
	const int32_t width = surface->pixels.width;
	const int32_t height = surface->pixels.height;
	if (width <= 0 || height <= 0)
	{
		return false;
	}

	for (int32_t cell_y = 0; cell_y < extent; ++cell_y)
	{
		const int32_t y0 = cell_y * height / extent;
		int32_t y1 = (cell_y + 1) * height / extent;
		if (y1 <= y0)
		{
			y1 = y0 + 1;
		}

		for (int32_t cell_x = 0; cell_x < extent; ++cell_x)
		{
			const int32_t x0 = cell_x * width / extent;
			int32_t x1 = (cell_x + 1) * width / extent;
			if (x1 <= x0)
			{
				x1 = x0 + 1;
			}

			uint32_t sum = 0;
			uint32_t count = 0;

			for (int32_t y = y0; y < y1 && y < height; ++y)
			{
				const uint8_t* line = surface->pixels.pixels + (size_t)y * (size_t)surface->pixels.stride;
				for (int32_t x = x0; x < x1 && x < width; ++x)
				{
					const uint8_t b = line[x * 4 + 0];
					const uint8_t g = line[x * 4 + 1];
					const uint8_t r = line[x * 4 + 2];
					sum += ((uint32_t)r * 77u + (uint32_t)g * 151u + (uint32_t)b * 28u) >> 8;
					count += 1;
				}
			}

			const uint32_t avg = count == 0 ? 0u : (sum / count);
			gray[cell_y * extent + cell_x] = (uint8_t)(avg > 255u ? 255u : avg);
		}
	}

	return true;
}

uint64_t df_files_calc_perceptual_hash_surface(const df_image* surface)
{
	uint8_t gray[DF_PHASH_PIXELS];
	if (!build_phash_gray(surface, gray))
	{
		return 0;
	}
	return df_perceptual_hash(dd_view_u8_make(gray, sizeof gray));
}

df_phash_rotations df_files_calc_perceptual_hash_rotations_surface(const df_image* surface)
{
	df_phash_rotations zero = {0};
	uint8_t gray[DF_PHASH_PIXELS];
	if (!build_phash_gray(surface, gray))
	{
		return zero;
	}
	return df_perceptual_hash_rotations(dd_view_u8_make(gray, sizeof gray));
}

df_phash_rotations df_files_calc_perceptual_hash_rotations(df_files* self, dd_view_u8 encoded)
{
	const ld_size decode_extent = {128, 128};
	df_image* s = df_files_bytes_to_surface(self, encoded, decode_extent, false, DF_DECODE_INTENT_THUMBNAIL);
	const df_phash_rotations r = df_files_calc_perceptual_hash_rotations_surface(s);
	df_image_release(s);
	return r;
}

uint64_t df_files_calc_perceptual_hash(df_files* self, dd_view_u8 encoded)
{
	const ld_size decode_extent = {128, 128};
	df_image* s = df_files_bytes_to_surface(self, encoded, decode_extent, false, DF_DECODE_INTENT_THUMBNAIL);
	const uint64_t h = df_files_calc_perceptual_hash_surface(s);
	df_image_release(s);
	return h;
}

/* ---- Save ---------------------------------------------------------------------------------------------------- */

static bool save_bytes_to_file(dd_view_u8 bytes, dd_string path)
{
	sys_open_mode mode = {0};
	mode.access = SYS_ACCESS_WRITE;
	mode.disposition = SYS_CREATE_ALWAYS;
	mode.share = SYS_SHARE_READ;
	sys_file f = {0};
	dd_error err = {0};
	if (sys_file_open(path, mode, &f, &err) != DD_OK)
	{
		return false;
	}
	size_t done = 0;
	dd_status st = DD_OK;
	if (bytes.len > 0)
	{
		st = sys_file_write_at(&f, 0, bytes, &done, &err);
	}
	if (st == DD_OK)
	{
		st = sys_file_flush(&f, &err);
	}
	sys_file_close(&f);
	return st == DD_OK && done == bytes.len;
}

bool df_files_save(df_files* self, dd_string path, const df_file_load_result* loaded)
{
	const df_image_format save_format = df_extension_to_format(sys_path_extension(path));
	const df_encoded_image* saved = NULL;

	if (df_encoded_image_is_valid(loaded->i) && loaded->i->format == save_format)
	{
		saved = df_encoded_image_retain(loaded->i);
	}
	else
	{
		df_file_encode_params encode_params = df_file_encode_params_default();
		const df_settings* cfg = df_setting();
		encode_params.jpeg_save_quality = cfg->convert.jpeg_quality;
		encode_params.webp_quality = cfg->convert.webp_quality;
		encode_params.webp_lossless = cfg->convert.webp_lossless;
		encode_params.jxl_quality = cfg->convert.jxl_quality;
		encode_params.jxl_lossless = cfg->convert.jxl_lossless;
		encode_params.avif_quality = cfg->convert.avif_quality;
		encode_params.avif_lossless = cfg->convert.avif_lossless;

		const df_image* surface = df_file_load_result_to_surface(loaded, (ld_size){0, 0}, false, NULL, 0,
		                                                         DF_DECODE_INTENT_DISPLAY);
		const lf_embedded_metadata none = {0};
		saved = df_files_surface_to_image(self, surface, &none, &encode_params, save_format, NULL);
		df_image_release(surface);
	}

	const bool ok = df_encoded_image_is_valid(saved) && save_bytes_to_file(df_encoded_image_data(saved), path);
	df_encoded_image_release(saved);
	return ok;
}

/* ---- Folder art & scanning ----------------------------------------------------------------------------------- */

static const uint64_t DF_MAX_FOLDER_ART_BYTES = UINT64_C(16) * 1024 * 1024;
static const uint64_t DF_MAX_BLOB_SIZE = UINT64_C(256) * 1024 * 1024;
static const uint64_t DF_TWO_FIFTY_SIX_K = UINT64_C(256) * 1024;

static df_encoded_image* read_folder_art_file(dd_string path)
{
	sys_path_state ps = {0};
	dd_error err = {0};
	if (sys_path_state_get(path, &ps, &err) != DD_OK || ps.presence != SYS_PRESENCE_FOUND)
	{
		return NULL;
	}
	if (ps.size < 16 || ps.size > DF_MAX_FOLDER_ART_BYTES)
	{
		return NULL;
	}

	uint8_t* buf = (uint8_t*)dd_alloc(df_alloc(), (size_t)ps.size);
	if (buf == NULL)
	{
		return NULL;
	}
	size_t got = 0;
	df_encoded_image* image = NULL;
	if (sys_file_read_all(path, dd_slice_u8_make(buf, (size_t)ps.size), &got, &err) == DD_OK && got == (size_t)ps.size)
	{
		df_encoded_image* loaded = df_load_image_file(dd_view_u8_make(buf, got));
		if (df_encoded_image_is_valid(loaded))
		{
			image = loaded;
		}
		else
		{
			df_encoded_image_release(loaded);
		}
	}
	dd_free(df_alloc(), buf, (size_t)ps.size);
	return image;
}

static const df_encoded_image* load_folder_art(dd_string path, df_file_type_ref ft)
{
	static const uint64_t CACHE_MS = 60 * 1000;

	const dd_string folder = sys_path_folder(path);
	const dd_string stem = path_stem(path);
	const bool is_audio = df_file_type_has_trait(ft, DF_FILE_TRAIT_VISUALIZE_AUDIO);

	if (!is_audio)
	{
		static const char* const suffixes[] = {"-poster.jpg", "-poster.png", "-thumb.jpg", "-thumb.png"};
		for (size_t i = 0; i < sizeof suffixes / sizeof suffixes[0]; i++)
		{
			char cand_name[DF_NAME_CAP];
			txt_str_out nb = txt_str_out_make(dd_slice_of(cand_name, sizeof cand_name - 1));
			txt_str_out_add(&nb, stem);
			txt_str_out_add(&nb, df_cs(suffixes[i]));
			char cand_path[DF_PATH_CAP];
			const dd_string full = combine_path_buf(folder, txt_str_out_text(&nb),
			                                        dd_slice_of(cand_path, sizeof cand_path - 1));
			df_encoded_image* art = read_folder_art_file(full);
			if (art != NULL)
			{
				return art;
			}
		}

		if (!df_is_named_for_its_folder(stem, sys_path_file_name(folder)))
		{
			return NULL;
		}
	}

	const uint64_t now = df_now_ms();
	sys_mutex_lock_exclusive(&state.folder_art_lock);
	if (df_text_ieq(df_text_of(dd_view_of(state.cached_art_folder, sizeof state.cached_art_folder)), folder) &&
	    state.cached_art_is_audio == is_audio && (now - state.cached_art_ms) < CACHE_MS)
	{
		const df_encoded_image* retained = df_encoded_image_retain(state.cached_art);
		sys_mutex_unlock_exclusive(&state.folder_art_lock);
		return retained;
	}
	sys_mutex_unlock_exclusive(&state.folder_art_lock);

	static const char* const album_names[] = {"Folder.jpg", "folder.jpg", "Folder.png", "cover.jpg",   "Cover.jpg",
	                                          "cover.png",  "front.jpg",  "Front.jpg",  "AlbumArt.jpg"};
	static const char* const film_names[] = {"poster.jpg", "Poster.jpg", "poster.png", "folder.jpg",
	                                         "Folder.jpg", "cover.jpg",  "movie.jpg"};

	const char* const* names = is_audio ? album_names : film_names;
	const size_t name_count = is_audio ? (sizeof album_names / sizeof album_names[0])
	                                   : (sizeof film_names / sizeof film_names[0]);

	df_encoded_image* art = NULL;
	for (size_t i = 0; i < name_count; i++)
	{
		char cand_path[DF_PATH_CAP];
		const dd_string full = combine_path_buf(folder, df_cs(names[i]), dd_slice_of(cand_path, sizeof cand_path - 1));
		art = read_folder_art_file(full);
		if (art != NULL)
		{
			break;
		}
	}

	sys_mutex_lock_exclusive(&state.folder_art_lock);
	(void)df_path_copy(dd_slice_of(state.cached_art_folder, sizeof state.cached_art_folder), folder);
	state.cached_art_is_audio = is_audio;
	df_encoded_image_release(state.cached_art);
	state.cached_art = NULL;
	if (art != NULL)
	{
		size_t total = 0;
		if (dd_add_size(sizeof(df_encoded_image), art->len, &total))
		{
			df_encoded_image* cached = (df_encoded_image*)df_shared_alloc_in(df_alloc_process(), total,
			                                                                 DF_SHARED_ENCODED_IMAGE, NULL);
			if (cached != NULL)
			{
				cached->len = art->len;
				cached->dimensions = art->dimensions;
				cached->format = art->format;
				cached->orientation = art->orientation;
				if (art->len > 0)
				{
					memcpy((uint8_t*)(cached + 1), (const uint8_t*)(art + 1), art->len);
				}
				state.cached_art = cached;
			}
		}
	}
	state.cached_art_ms = now;
	sys_mutex_unlock_exclusive(&state.folder_art_lock);

	return art;
}

df_file_scan_result df_files_scan_file(df_files* self, dd_string path, bool load_thumb, df_file_type_ref ft,
                                       dd_string xmp_sidecar, ld_size max_thumb_size, lf_scan_intent intent,
                                       bool want_image)
{
	sys_file f = {0};
	if (!df_file_type_has_trait(ft, DF_FILE_TRAIT_RAW))
	{
		sys_open_mode mode = {0};
		mode.access = SYS_ACCESS_READ;
		mode.disposition = SYS_OPEN_EXISTING;
		mode.share = SYS_SHARE_ALL;
		dd_error err = {0};
		(void)sys_file_open(path, mode, &f, &err);
	}

	const df_file_scan_result res = df_files_scan_open_file(self, f.native != 0 ? &f : NULL, path, load_thumb, ft,
	                                                        xmp_sidecar, max_thumb_size, intent, want_image);
	sys_file_close(&f);
	return res;
}

static df_file_scan_result scan_c64_file(dd_string extension, dd_view_u8 file)
{
	df_array unpacked;
	df_array_init(&unpacked, sizeof(uint8_t));
	df_c64_media media = DF_C64_MEDIA_NONE;
	(void)df_c64_open_parts(extension, &file, 1, &unpacked, &media);
	const df_file_scan_result result = df_files_scan_c64_media(unpacked.count != 0 ? df_array_bytes(&unpacked) : file);
	df_array_free(&unpacked);
	return result;
}

static df_file_scan_result scan_file_impl(df_files* self, const sys_file* f, const dd_file_reader* reader,
                                          dd_string path, bool load_thumb, df_file_type_ref ft, dd_string xmp_sidecar,
                                          ld_size max_thumb_size, lf_scan_intent intent, bool want_image)
{
	df_file_scan_result result;
	df_file_scan_result_init(&result);

	df_file_counters* perf = df_file_perf();
	file_perf_add_u64(&perf->scans, 1);
	df_record_file_op(ft, DF_FILE_OP_READ);
	const uint64_t t0 = df_now_ms();

	if (df_file_type_has_trait(ft, DF_FILE_TRAIT_RAW))
	{
		result = df_files_scan_raw(path, xmp_sidecar, load_thumb, max_thumb_size, intent);
	}
	else if (reader != NULL && reader->size != NULL && reader->read_at != NULL)
	{
		const uint64_t file_len = reader->size(reader->ctx);
		dd_error err = {0};
		{
			const bool is_bitmap = df_file_type_has_trait(ft, DF_FILE_TRAIT_BITMAP);
			const bool is_small_file = file_len < DF_TWO_FIFTY_SIX_K;
			const bool load_from_mem = load_thumb && is_bitmap;
			const bool fits_in_memory = (file_len == (uint64_t)(size_t)file_len);
			const bool can_load_whole_file = fits_in_memory && file_len <= DF_MAX_BLOB_SIZE;

			uint8_t* data = NULL;
			size_t data_len = 0;

			if ((is_small_file || load_from_mem) && can_load_whole_file && file_len > 0)
			{
				data = (uint8_t*)dd_alloc(df_alloc(), (size_t)file_len);
				if (data != NULL)
				{
					size_t got = 0;
					if (reader->read_at(reader->ctx, 0, dd_slice_u8_make(data, (size_t)file_len), &got) != DD_OK ||
					    got != (size_t)file_len)
					{
						dd_free(df_alloc(), data, (size_t)file_len);
						const uint64_t elapsed_us = (df_now_ms() - t0) * 1000u;
						file_perf_add_u64(&perf->scan_us, elapsed_us);
						df_perf_max_u32(&perf->scan_max_us, (uint32_t)elapsed_us);
						return result;
					}
					data_len = got;
				}
			}

			if (is_bitmap)
			{
				if (data != NULL)
				{
					result = df_files_scan_still_bytes(self, dd_view_u8_make(data, data_len), intent, load_thumb,
					                                   want_image, max_thumb_size);
				}
				else
				{
					if (load_from_mem && file_len > DF_MAX_BLOB_SIZE)
					{
						char msg[256];
						const dd_string name = sys_path_file_name(path);
						snprintf(msg, sizeof msg, "%.*s is too large to thumbnail (%" PRIu64 " bytes)", (int)name.len,
						         (const char*)name.p, file_len);
						df_log(df_cs("df_files_scan_open_file"), df_cs(msg));
						result = df_scan_photo(reader, intent, false, self);
					}
					else
					{
						result = df_scan_photo(reader, intent, load_thumb, self);
					}
				}
			}
			else if (df_file_type_has_trait(ft, DF_FILE_TRAIT_SID_TUNE))
			{
				result = df_files_scan_sid(dd_view_u8_make(data, data_len));
			}
			else if (df_file_type_has_trait(ft, DF_FILE_TRAIT_COMMODORE))
			{
				const dd_string extension = sys_path_extension(path);
				if (data != NULL)
				{
					result = scan_c64_file(extension, dd_view_u8_make(data, data_len));
				}
				else if (file_len > 0 && file_len < C64_SESSION_FILE_LIMIT)
				{
					const size_t len = (size_t)file_len;
					uint8_t* whole = (uint8_t*)dd_alloc(df_alloc(), len);
					if (whole != NULL)
					{
						size_t got = 0;
						if (sys_file_read_at(f, 0, dd_slice_u8_make(whole, len), &got, &err) == DD_OK && got == len)
						{
							result = scan_c64_file(extension, dd_view_u8_make(whole, len));
						}
						dd_free(df_alloc(), whole, len);
					}
				}
			}
			else if (df_file_type_has_trait(ft, DF_FILE_TRAIT_AV))
			{
				df_media_scan_read read = df_scan_media_file(f, intent, true);
				const bool read_whole = read.scan != NULL && read.scan->success != 0;
				const bool complete = read_whole && read.scan->complete != 0;
				df_apply_media_scan(&result, &read, complete);
				df_media_scan_read_free(&read);
				result.success = complete;

				if (load_thumb || !complete)
				{
					struct df_av_format_decoder* decoder = df_av_format_decoder_create();
					if (decoder != NULL)
					{
						const df_media_intent open_intent = load_thumb ? DF_MEDIA_INTENT_THUMBNAIL
						                                               : (intent == LF_SCAN_INTENT_INDEX
						                                                      ? DF_MEDIA_INTENT_METADATA
						                                                      : DF_MEDIA_INTENT_PLAYBACK);
						if (df_av_format_decoder_open_path(decoder, path, open_intent))
						{
							if (result.cover_art == NULL)
							{
								const df_image* cover = df_av_format_decoder_cover_art(decoder);
								if (cover != NULL)
								{
									result.cover_art = df_files_surface_to_thumbnail(self, cover);
								}
							}
							if (load_thumb)
							{
								df_av_format_decoder_init_streams(decoder, -1, -1, false, true, false);
								const int32_t pos_num = df_file_type_has_trait(ft, DF_FILE_TRAIT_THUMBNAIL) ? 10 : 0;
								const int32_t pos_den = 100;
								df_image* thumb = NULL;
								if (df_av_format_decoder_extract_thumbnail(decoder, &thumb, max_thumb_size, pos_num,
								                                           pos_den, false, 0.0, NULL, 0) &&
								    thumb != NULL)
								{
									result.thumbnail_surface = thumb;
								}
							}
							if (!complete)
							{
								df_av_format_decoder_extract_metadata(decoder, &result, !read_whole);
							}
							result.success = true;
						}
						df_av_format_decoder_destroy(decoder);
					}
				}

				if (df_file_scan_result_xmp_bytes(&result).len == 0 && xmp_sidecar.len > 0)
				{
					char sc_path[DF_PATH_CAP];
					const dd_string full_sc = combine_path_buf(sys_path_folder(path), xmp_sidecar,
					                                           dd_slice_of(sc_path, sizeof sc_path - 1));
					size_t needed = 0;
					if (sys_file_read_all(full_sc, dd_slice_u8_make(NULL, 0), &needed, &err) == DD_TOO_SMALL &&
					    needed > 0 && needed <= DF_MAX_BLOB_SIZE)
					{
						if (df_array_reserve(&result.xmp_packet, needed) == DD_OK)
						{
							size_t got = 0;
							if (sys_file_read_all(full_sc, dd_slice_u8_make(result.xmp_packet.p, needed), &got, &err) ==
							    DD_OK)
							{
								result.xmp_packet.count = got;
								result.has_xmp_packet = true;
							}
						}
					}
				}

				if (df_setting()->read_nfo && df_file_type_has_trait(ft, DF_FILE_TRAIT_VIDEO_METADATA))
				{
					df_nfo_details* nfo = (df_nfo_details*)dd_alloc(df_alloc(), sizeof *nfo);
					if (nfo != NULL)
					{
						df_read_video_nfo(path, nfo);
						if (df_nfo_details_is_empty(nfo))
						{
							dd_free(df_alloc(), nfo, sizeof *nfo);
						}
						else
						{
							result.nfo = nfo;
						}
					}
				}

				if (load_thumb && result.cover_art == NULL)
				{
					result.cover_art = load_folder_art(path, ft);
				}
			}

			if (!is_bitmap && data != NULL && data_len > 0)
			{
				result.crc32c = df_crc32c(dd_view_u8_make(data, data_len));
			}

			if (data != NULL)
			{
				dd_free(df_alloc(), data, (size_t)file_len);
			}
		}
	}

	const uint64_t elapsed_us = (df_now_ms() - t0) * 1000u;
	file_perf_add_u64(&perf->scan_us, elapsed_us);
	df_perf_max_u32(&perf->scan_max_us, (uint32_t)elapsed_us);
	return result;
}

df_file_scan_result df_files_scan_open_file(df_files* self, const sys_file* f, dd_string path, bool load_thumb,
                                            df_file_type_ref ft, dd_string xmp_sidecar, ld_size max_thumb_size,
                                            lf_scan_intent intent, bool want_image)
{
	if (f != NULL && f->native != 0)
	{
		sys_file local_f = *f;
		const dd_file_reader reader = sys_file_reader(&local_f);
		return scan_file_impl(self, &local_f, &reader, path, load_thumb, ft, xmp_sidecar, max_thumb_size, intent,
		                      want_image);
	}
	return scan_file_impl(self, NULL, NULL, path, load_thumb, ft, xmp_sidecar, max_thumb_size, intent, want_image);
}

df_file_scan_result df_files_scan_reader(df_files* self, const dd_file_reader* reader, dd_string path, bool load_thumb,
                                         df_file_type_ref ft, dd_string xmp_sidecar, ld_size max_thumb_size,
                                         lf_scan_intent intent, bool want_image)
{
	return scan_file_impl(self, NULL, reader, path, load_thumb, ft, xmp_sidecar, max_thumb_size, intent, want_image);
}

dd_status df_files_read_thumbnail_source(dd_string path, df_file_type_ref ft, df_array* out)
{
	df_array_clear(out);
	if (!df_file_type_has_trait(ft, DF_FILE_TRAIT_BITMAP) || df_file_type_has_trait(ft, DF_FILE_TRAIT_RAW))
	{
		return DD_OK;
	}
	df_record_file_op(ft, DF_FILE_OP_READ);

	sys_open_mode mode = {0};
	mode.access = SYS_ACCESS_READ;
	mode.disposition = SYS_OPEN_EXISTING;
	mode.share = SYS_SHARE_ALL;
	sys_file f = {0};
	dd_error err = {0};
	if (sys_file_open(path, mode, &f, &err) != DD_OK)
	{
		return DD_OK;
	}

	uint64_t file_len = 0;
	if (sys_file_size(&f, &file_len, &err) == DD_OK && file_len > 0 && file_len == (uint64_t)(size_t)file_len &&
	    file_len <= DF_MAX_BLOB_SIZE)
	{
		if (df_array_reserve(out, (size_t)file_len) == DD_OK)
		{
			size_t got = 0;
			if (sys_file_read_at(&f, 0, dd_slice_u8_make(out->p, (size_t)file_len), &got, &err) == DD_OK &&
			    got == (size_t)file_len)
			{
				out->count = got;
			}
		}
	}

	sys_file_close(&f);
	return DD_OK;
}

df_file_scan_result df_files_scan_thumbnail_source(df_files* self, dd_view_u8 data, ld_size max_thumb_size)
{
	df_file_counters* perf = df_file_perf();
	file_perf_add_u64(&perf->scans, 1);
	const uint64_t t0 = df_now_ms();
	const df_file_scan_result res = df_files_scan_still_bytes(self, data, LF_SCAN_INTENT_INDEX, true, false,
	                                                          max_thumb_size);
	const uint64_t elapsed_us = (df_now_ms() - t0) * 1000u;
	file_perf_add_u64(&perf->scan_us, elapsed_us);
	df_perf_max_u32(&perf->scan_max_us, (uint32_t)elapsed_us);
	return res;
}

df_file_scan_result df_files_scan_still_bytes(df_files* self, dd_view_u8 data, lf_scan_intent intent, bool load_thumb,
                                              bool want_image, ld_size max_thumb_size)
{
	dd_view_file vf = {data};
	const dd_file_reader reader = dd_view_file_reader(&vf);

	const lf_image_format detected = data.len >= sizeof(df_pack128) ? df_still_format_of(dd_view_u8_make(data.p, 16))
	                                                                : LF_IMAGE_FORMAT_UNKNOWN;
	const bool keep_encoded = (load_thumb || want_image) && df_is_image_format(detected);

	df_file_scan_result result = df_scan_photo(&reader, intent, load_thumb && !keep_encoded, self);
	result.crc32c = df_crc32c(data);

	if (keep_encoded)
	{
		const df_still_format* still = df_find_still_format(detected);
		const df_image_format fmt = still != NULL ? still->encoded : DF_IMAGE_FORMAT_UNKNOWN;
		const df_encoded_image* img = df_encoded_image_make(data, df_file_scan_result_dimensions(&result), fmt,
		                                                    result.orientation);
		result.thumbnail_image = img;
		result.full_image = df_encoded_image_retain(img);
	}
	else if (load_thumb && result.thumbnail_surface == NULL)
	{
		df_image* s = df_files_bytes_to_surface(self, data, max_thumb_size, true, DF_DECODE_INTENT_THUMBNAIL);
		if (s != NULL)
		{
			result.thumbnail_image = df_files_surface_to_thumbnail(self, s);
			df_image_release(s);
		}
	}

	return result;
}

df_encoded_image* df_load_image_file(dd_view_u8 file)
{
	if (file.len <= 16 || file.p == NULL)
	{
		return NULL;
	}

	const lf_image_format detected = df_still_format_of(dd_view_u8_make(file.p, 16));
	if (df_is_image_format(detected))
	{
		dd_view_file vf = {file};
		const dd_file_reader reader = dd_view_file_reader(&vf);
		df_file_scan_result info = df_scan_photo(&reader, LF_SCAN_INTENT_INDEX, false, NULL);
		const df_still_format* still = df_find_still_format(info.format);
		const df_image_format fmt = still != NULL ? still->encoded : DF_IMAGE_FORMAT_UNKNOWN;
		df_encoded_image* img = df_encoded_image_make(file, df_file_scan_result_dimensions(&info), fmt,
		                                              info.orientation);
		df_file_scan_result_free(&info);
		return img;
	}
	if (detected != LF_IMAGE_FORMAT_UNKNOWN)
	{
		df_files ff;
		if (df_files_init(&ff) != DD_OK)
		{
			return NULL;
		}
		df_image* surface = df_files_bytes_to_surface(&ff, file, (ld_size){0, 0}, false, DF_DECODE_INTENT_DISPLAY);
		df_files_free(&ff);
		if (surface != NULL)
		{
			const lf_embedded_metadata none = {0};
			df_encoded_image* img = df_save_png(surface, &none, NULL, NULL);
			df_image_release(surface);
			return img;
		}
	}
	return NULL;
}

df_file_load_result df_files_load(df_files* self, dd_string path, bool can_load_preview, df_decode_intent intent)
{
	(void)self;
	df_last_loaded_type_set(path);
	df_file_counters* perf = df_file_perf();
	file_perf_add_u64(&perf->loads, 1);
	const uint64_t t0 = df_now_ms();

	df_file_load_result result;
	df_file_load_result_init(&result);

	const df_file_type_ref mt = df_files_file_type_from_name(path);
	df_record_file_op(mt, DF_FILE_OP_READ);

	if (df_file_type_has_trait(mt, DF_FILE_TRAIT_BITMAP))
	{
		if (df_file_type_has_trait(mt, DF_FILE_TRAIT_RAW))
		{
			result = df_load_raw(path, can_load_preview, intent == DF_DECODE_INTENT_EDIT);
		}
		else
		{
			sys_path_state ps = {0};
			dd_error err = {0};
			if (sys_path_state_get(path, &ps, &err) == DD_OK && ps.size > DF_MAX_BLOB_SIZE)
			{
				char msg[256];
				const dd_string name = sys_path_file_name(path);
				snprintf(msg, sizeof msg, "%.*s is too large to load (%" PRIu64 " bytes)", (int)name.len,
				         (const char*)name.p, ps.size);
				df_log(df_cs("df_files_load"), df_cs(msg));
				result.reason = DF_LOAD_FAILURE_TOO_LARGE;
			}
			else if (ps.presence == SYS_PRESENCE_FOUND && ps.size > 16 && ps.size <= DF_MAX_BLOB_SIZE)
			{
				uint8_t* file_buf = (uint8_t*)dd_alloc(df_alloc(), (size_t)ps.size);
				if (file_buf != NULL)
				{
					size_t got = 0;
					if (sys_file_read_all(path, dd_slice_u8_make(file_buf, (size_t)ps.size), &got, &err) == DD_OK &&
					    got > 16)
					{
						const dd_view_u8 file_view = dd_view_u8_make(file_buf, got);
						const lf_image_format detected = df_still_format_of(dd_view_u8_make(file_buf, 16));
						const df_still_format* still = df_find_still_format(detected);

						if (df_is_image_format(detected))
						{
							result.i = df_load_image_file(file_view);
							result.success = df_encoded_image_is_valid(result.i);

							if (result.success && intent == DF_DECODE_INTENT_EDIT)
							{
								if (detected == LF_IMAGE_FORMAT_PNG)
								{
									result.s = df_load_png(file_view, true, &result.signal, false);
									if (result.s == NULL)
									{
										df_array_clear(&result.signal.profile);
										result.signal.has_hdr = false;
										memset(&result.signal.hdr, 0, sizeof result.signal.hdr);
										result.signal.narrowed = false;
										result.signal.tone_mapped = false;
										result.signal.gain_map = false;
									}
								}
								else if (detected == LF_IMAGE_FORMAT_JPEG)
								{
									result.signal.gain_map = (lf_find_jpeg_gain_map(file_view).len != 0);
								}
							}
						}
						else
						{
							df_load_diagnostic diagnostic = {0};
							df_picture_signal* edit = (intent == DF_DECODE_INTENT_EDIT) ? &result.signal : NULL;

							if (still != NULL && still->load != NULL)
							{
								result.s = still->load(file_view, &diagnostic, edit);
								if (edit != NULL && detected == LF_IMAGE_FORMAT_HEIF && result.s != NULL)
								{
									df_gain_map_surface gm = {0};
									result.signal.gain_map = df_load_heif_gain_map(file_view, true, &gm);
									df_gain_map_surface_free(&gm);
								}
							}
							else
							{
								dd_view_file vf = {file_view};
								const dd_file_reader reader = dd_view_file_reader(&vf);
								df_file_scan_result scanned = df_scan_photo(&reader, LF_SCAN_INTENT_INDEX, false, NULL);
								const ld_size scanned_dims = df_file_scan_result_dimensions(&scanned);
								df_file_scan_result_free(&scanned);

								if (ld_size_is_empty(scanned_dims) ||
								    !df_reject_over_budget_source(&diagnostic, scanned_dims, df_cs("image"), 4))
								{
									df_image* decoded = df_av_decode_still(file_view, (ld_size){0, 0},
									                                       sys_path_extension(path), &diagnostic);
									if (decoded == NULL && !diagnostic.over_budget && detected == LF_IMAGE_FORMAT_TIFF)
									{
										decoded = decode_tiff_page(file_view);
									}
									if (decoded != NULL && intent != DF_DECODE_INTENT_EDIT)
									{
										df_show_profile_as_srgb(file_view, decoded);
									}
									result.s = decoded;
								}
							}

							result.success = (result.s != NULL);
							if (!result.success)
							{
								result.source_dimensions = diagnostic.source_dimensions;
								result.reason = diagnostic.over_budget ? DF_LOAD_FAILURE_TOO_LARGE
								                                       : DF_LOAD_FAILURE_UNREADABLE;
							}
						}

						if (result.success && intent == DF_DECODE_INTENT_EDIT && !result.signal.has_hdr &&
						    !result.signal.tone_mapped)
						{
							const lf_scan_parts* scanned = NULL;
							bool allocated = false;
							if (df_scan_memory(file_view, df_alloc(), &scanned, &allocated, &err) == DD_OK &&
							    scanned != NULL)
							{
								const dd_view_u8 icc = lf_scan_parts_bytes(scanned, LF_PART_ICC);
								dd_arena scratch;
								dd_arena_init_growable(&scratch, df_alloc(), 16 * 1024);
								if (lf_icc_maps_to_srgb(icc, &scratch))
								{
									(void)df_array_append(&result.signal.profile, icc);
								}
								dd_arena_free(&scratch);
								if (allocated)
								{
									dd_block_free(&scanned->block, df_alloc());
								}
							}
						}
					}
					dd_free(df_alloc(), file_buf, (size_t)ps.size);
				}
			}
		}
	}

	const uint64_t elapsed_us = (df_now_ms() - t0) * 1000u;
	file_perf_add_u64(&perf->load_us, elapsed_us);
	df_perf_max_u32(&perf->load_max_us, (uint32_t)elapsed_us);
	return result;
}

draw_simple_transform df_angle_to_transform(int32_t a)
{
	if (a == -90 || a == 270)
	{
		return DRAW_SIMPLE_ROT_90;
	}
	if (a == 90 || a == -270)
	{
		return DRAW_SIMPLE_ROT_270;
	}
	if (a == 180 || a == -180)
	{
		return DRAW_SIMPLE_ROT_180;
	}
	return DRAW_SIMPLE_NONE;
}

df_image_format df_extension_to_format(dd_string ext)
{
	if (df_text_ieq(ext, df_cs(".jpg")) || df_text_ieq(ext, df_cs(".jpeg")) || df_text_ieq(ext, df_cs(".jpe")) ||
	    df_text_ieq(ext, df_cs("jpg")) || df_text_ieq(ext, df_cs("jpeg")) || df_text_ieq(ext, df_cs("jpe")))
	{
		return DF_IMAGE_FORMAT_JPEG;
	}
	if (df_text_ieq(ext, df_cs(".png")) || df_text_ieq(ext, df_cs("png")))
	{
		return DF_IMAGE_FORMAT_PNG;
	}
	if (df_text_ieq(ext, df_cs(".webp")) || df_text_ieq(ext, df_cs("webp")))
	{
		return DF_IMAGE_FORMAT_WEBP;
	}
	if (df_text_ieq(ext, df_cs(".jxl")) || df_text_ieq(ext, df_cs("jxl")))
	{
		return DF_IMAGE_FORMAT_JXL;
	}
	if (df_text_ieq(ext, df_cs(".avif")) || df_text_ieq(ext, df_cs("avif")))
	{
		return DF_IMAGE_FORMAT_AVIF;
	}
	return DF_IMAGE_FORMAT_UNKNOWN;
}

df_encoded_image* df_save_surface(df_image_format format, const df_image* surface, const lf_embedded_metadata* metadata,
                                  const df_file_encode_params* params, dd_error* error)
{
	switch (format)
	{
	case DF_IMAGE_FORMAT_JPEG: return df_save_jpeg(surface, metadata, params, NULL, error);
	case DF_IMAGE_FORMAT_PNG:
		return df_save_png(surface, metadata, params != NULL && params->has_hdr ? &params->hdr : NULL, error);
	case DF_IMAGE_FORMAT_WEBP: return df_save_webp(surface, metadata, params, error);
	case DF_IMAGE_FORMAT_JXL: return df_save_jxl(surface, metadata, params, DD_ORIENTATION_NONE, error);
	case DF_IMAGE_FORMAT_AVIF: return df_save_avif(surface, metadata, params, DD_ORIENTATION_NONE, error);
	case DF_IMAGE_FORMAT_UNKNOWN: break;
	}
	(void)dd_fail(error, DD_UNSUPPORTED, df_cs("unsupported image format"));
	return NULL;
}

/* ---- Decoded bytes & clipboard image ------------------------------------------------------------------------- */

const df_image* df_load_image_file_bytes(dd_view_u8 data)
{
	if (data.len == 0 || data.p == NULL)
	{
		return NULL;
	}
	df_files ff;
	if (df_files_init(&ff) != DD_OK)
	{
		return NULL;
	}
	df_image* surface = df_files_bytes_to_surface(&ff, data, (ld_size){0, 0}, false, DF_DECODE_INTENT_DISPLAY);
	df_files_free(&ff);
	return surface;
}

pf_clip_data df_clipboard_image_of(const df_file_load_result* loaded)
{
	pf_clip_data clip = {0};
	if (loaded == NULL || !loaded->success)
	{
		df_image_release(state.clipboard_image);
		state.clipboard_image = NULL;
		return clip;
	}
	const df_image* s = df_file_load_result_to_surface(loaded, (ld_size){0, 0}, false, NULL, 0,
	                                                   DF_DECODE_INTENT_DISPLAY);
	if (s == NULL)
	{
		return clip;
	}
	df_image_release(state.clipboard_image);
	state.clipboard_image = s;

	clip.image = df_image_view(s);
	clip.image.orientation = DD_ORIENTATION_TOP_LEFT;
	if (loaded->i != NULL && loaded->i->format == DF_IMAGE_FORMAT_PNG)
	{
		clip.png = df_encoded_image_data(loaded->i);
	}
	return clip;
}

/* ---- Gain map editing ---------------------------------------------------------------------------------------- */

bool df_edited_gain_map(const df_gain_map_surface* gain_map, const df_image_edits* edits, ld_size photo_extent,
                        df_gain_map_surface* out)
{
	if (gain_map == NULL || gain_map->pixels == NULL || edits == NULL || out == NULL || ld_size_is_empty(photo_extent))
	{
		return false;
	}

	const ld_size map = {gain_map->pixels->pixels.width, gain_map->pixels->pixels.height};
	if (ld_size_is_empty(map))
	{
		return false;
	}

	const double across = (double)map.width / (double)photo_extent.width;
	const double down = (double)map.height / (double)photo_extent.height;
	const double max_scale = across > down ? across : down;
	const int32_t min_dim = map.width < map.height ? map.width : map.height;
	if (fabs(across - down) > 0.02 * max_scale + 1.0 / (double)min_dim)
	{
		df_log(df_cs("df_edited_gain_map"), df_cs("the gain map does not stand as its photo does, and is left behind"));
		return false;
	}

	df_image_edits gm_edits;
	df_image_edits_init(&gm_edits);
	if (df_image_edits_has_crop_bounds(edits))
	{
		df_quadd crop = df_image_edits_crop_bounds(edits, photo_extent);
		for (int32_t i = 0; i < 4; ++i)
		{
			crop.points[i].x = crop.points[i].x * (double)map.width / (double)photo_extent.width;
			crop.points[i].y = crop.points[i].y * (double)map.height / (double)photo_extent.height;
		}
		gm_edits.crop = crop;
	}
	if (df_image_edits_has_scale(edits))
	{
		gm_edits.scale.width = df_max_i32(1, (int32_t)llround((double)edits->scale.width * (double)map.width /
		                                                      (double)photo_extent.width));
		gm_edits.scale.height = df_max_i32(1, (int32_t)llround((double)edits->scale.height * (double)map.height /
		                                                       (double)photo_extent.height));
	}
	gm_edits.perspective_horizontal = edits->perspective_horizontal;
	gm_edits.perspective_vertical = edits->perspective_vertical;

	const df_image* edited = df_apply_image_edits(gain_map->pixels, &gm_edits, NULL, 0, NULL, df_bytes_empty());
	if (edited == NULL)
	{
		return false;
	}

	df_gain_map_surface_free(out);
	out->pixels = edited;
	out->metadata = gain_map->metadata;
	return true;
}

/* ---- File read stream ---------------------------------------------------------------------------------------- */

void df_file_read_stream_init(df_file_read_stream* s)
{
	if (s == NULL)
	{
		return;
	}
	memset(s, 0, sizeof *s);
	df_array_init(&s->buffer, 1);
}

void df_file_read_stream_close(df_file_read_stream* s)
{
	if (s == NULL)
	{
		return;
	}
	if (s->file.native != 0)
	{
		sys_file_close(&s->file);
	}
	s->size = 0;
	s->window_start = 0;
	s->window_len = 0;
	df_array_free(&s->buffer);
}

bool df_file_read_stream_open(df_file_read_stream* s, dd_string path)
{
	if (s == NULL)
	{
		return false;
	}
	if (s->file.native != 0)
	{
		sys_file_close(&s->file);
	}
	s->size = 0;
	s->window_start = 0;
	s->window_len = 0;
	df_array_clear(&s->buffer);

	if (path.len == 0)
	{
		return false;
	}

	const sys_open_mode mode = {SYS_ACCESS_READ, SYS_OPEN_EXISTING, SYS_SHARE_ALL, 0, true};
	if (sys_file_open(path, mode, &s->file, NULL) != DD_OK)
	{
		return false;
	}
	if (sys_file_size(&s->file, &s->size, NULL) != DD_OK)
	{
		sys_file_close(&s->file);
		s->size = 0;
		return false;
	}
	return true;
}

bool df_file_read_stream_read(df_file_read_stream* s, uint64_t offset, uint8_t* out, size_t len)
{
	if (len == 0)
	{
		return true;
	}
	if (s == NULL || s->file.native == 0 || out == NULL || offset > s->size || len > s->size - offset)
	{
		return false;
	}

	const uint64_t wanted_end = offset + (uint64_t)len;
	const uint64_t loaded_end = s->window_start + (uint64_t)s->window_len;
	if (wanted_end > loaded_end || offset < s->window_start)
	{
		const uint64_t block_size = UINT64_C(64) * UINT64_C(1024);
		const uint64_t new_start = offset > block_size
		                               ? (((offset - block_size + block_size - 1u) / block_size) * block_size)
		                               : 0u;
		const uint64_t rounded_end = ((wanted_end + block_size - 1u) / block_size) * block_size;
		const uint64_t new_end = rounded_end < s->size ? rounded_end : s->size;
		const uint64_t window = new_end - new_start;
		const size_t new_len = (size_t)window;
		if ((uint64_t)new_len != window)
		{
			return false;
		}

		s->window_start = 0;
		s->window_len = 0;
		if (df_array_reserve(&s->buffer, new_len) != DD_OK)
		{
			return false;
		}
		s->buffer.count = new_len;
		size_t got = 0;
		if (sys_file_read_at(&s->file, new_start, dd_slice_u8_make(s->buffer.p, new_len), &got, NULL) != DD_OK ||
		    got != new_len)
		{
			return false;
		}
		s->window_start = new_start;
		s->window_len = new_len;
	}

	memcpy(out, s->buffer.p + (size_t)(offset - s->window_start), len);
	return true;
}

/* ---- Media name scanning & derivation ------------------------------------------------------------------------ */

static bool mn_is_space(uint8_t c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r';
}

static bool mn_is_digit(uint8_t c)
{
	return c >= '0' && c <= '9';
}

static bool mn_is_letter(uint8_t c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static uint8_t mn_lower(uint8_t c)
{
	return (c >= 'A' && c <= 'Z') ? (uint8_t)(c - 'A' + 'a') : c;
}

static bool mn_all_digits(dd_string s)
{
	if (s.len == 0)
	{
		return false;
	}
	for (size_t i = 0; i < s.len; ++i)
	{
		if (!mn_is_digit(s.p[i]))
		{
			return false;
		}
	}
	return true;
}

static int32_t mn_to_int(dd_string digits)
{
	int32_t value = 0;
	for (size_t i = 0; i < digits.len; ++i)
	{
		value = value * 10 + (int32_t)(digits.p[i] - '0');
	}
	return value;
}

static int32_t mn_read_number(dd_string s, size_t* idx, size_t max_digits)
{
	size_t i = *idx;
	const size_t start = i;
	int32_t value = 0;
	while (i < s.len && mn_is_digit(s.p[i]))
	{
		if (i - start == max_digits)
		{
			*idx = i;
			return -1;
		}
		value = value * 10 + (int32_t)(s.p[i] - '0');
		++i;
	}
	*idx = i;
	return i == start ? -1 : value;
}

static bool mn_is_year(dd_string s)
{
	return s.len == 4 && mn_all_digits(s) && ((s.p[0] == '1' && s.p[1] == '9') || (s.p[0] == '2' && s.p[1] == '0'));
}

static bool mn_is_month(dd_string s)
{
	return s.len == 2 &&
	       ((s.p[0] == '0' && s.p[1] >= '1' && s.p[1] <= '9') || (s.p[0] == '1' && s.p[1] >= '0' && s.p[1] <= '2'));
}

static bool mn_is_day(dd_string s)
{
	return s.len == 2 && mn_all_digits(s) &&
	       ((s.p[0] == '0' && s.p[1] != '0') || s.p[0] == '1' || s.p[0] == '2' || (s.p[0] == '3' && s.p[1] <= '1'));
}

static bool mn_is_dimensions(dd_string t)
{
	size_t i = 0;
	while (i < t.len && mn_is_digit(t.p[i]))
	{
		++i;
	}
	const size_t width_digits = i;
	if (width_digits < 3 || width_digits > 5 || i >= t.len || mn_lower(t.p[i]) != 'x')
	{
		return false;
	}
	const size_t height_start = ++i;
	while (i < t.len && mn_is_digit(t.p[i]))
	{
		++i;
	}
	const size_t height_digits = i - height_start;
	if (height_digits < 3 || height_digits > 5 || i != t.len)
	{
		return false;
	}
	return mn_to_int(dd_string_make(t.p, width_digits)) >= 320 &&
	       mn_to_int(dd_string_make(t.p + height_start, height_digits)) >= 200;
}

static bool mn_in_list(dd_string t, const char* const* words, size_t count)
{
	for (size_t i = 0; i < count; ++i)
	{
		if (df_text_ieq(t, df_cs(words[i])))
		{
			return true;
		}
	}
	return false;
}

static bool mn_is_hard_tag(dd_string t)
{
	static const char* const words[] = {
		"480p",     "720p",    "720",   "1080p",     "1080", "1440p",       "1440",   "2160p",  "2160",
		"4320p",    "4320",    "4k",    "8k",        "uhd",  "hdtv",        "x264",   "x265",   "h264",
		"h265",     "hevc",    "av1",   "ac3",       "eac3", "ddp",         "dts",    "aac",    "brrip",
		"bdrip",    "bluray",  "hdrip", "dvdrip",    "web",  "webdl",       "webrip", "pdtv",   "dvdscr",
		"xvid",     "hdr",     "hdr10", "hdr10plus", "dv",   "dolbyvision", "remux",  "proper", "repack",
		"internal", "unrated", "10bit", "extended",  "5.1",  "7.1",
	};
	return mn_in_list(t, words, sizeof words / sizeof words[0]) || mn_is_dimensions(t);
}

static bool mn_is_strong_tag(dd_string t)
{
	static const char* const words[] = {
		"480p",   "576p", "720p", "1080p",   "1080i",  "1440p", "2160p",  "4320p", "x264",  "x265",    "h264",
		"h265",   "hevc", "avc",  "xvid",    "divx",   "av1",   "bluray", "bdrip", "brrip", "bdremux", "remux",
		"dvdrip", "dvdr", "hdtv", "hdtvrip", "webrip", "webdl", "hdrip",  "pdtv",  "sdtv",  "uhd",     "4k",
	};
	return mn_in_list(t, words, sizeof words / sizeof words[0]);
}

static bool mn_is_soft_tag(dd_string t)
{
	static const char* const words[] = {
		"german",      "french",     "truefrench", "multi",      "multisubs",  "dubbed",    "subbed",     "subfrench",
		"vostfr",      "nordic",     "swedish",    "danish",     "norwegian",  "finnish",   "dutch",      "flemish",
		"spanish",     "castellano", "latino",     "italian",    "polish",     "czech",     "slovak",     "russian",
		"ukrainian",   "hungarian",  "turkish",    "korean",     "japanese",   "chinese",   "portuguese", "hindi",
		"icelandic",   "estonian",   "latvian",    "lithuanian", "romanian",   "bulgarian", "croatian",   "serbian",
		"slovenian",   "greek",      "hebrew",     "arabic",     "thai",       "vff",       "vfq",        "vfi",
		"swesub",      "nlsub",      "dksub",      "fisub",      "nosub",      "plsub",     "engsub",     "dl",
		"pl",          "latin",      "ger",        "ita",        "spa",        "kor",       "jap",        "rus",
		"remastered",  "uncut",      "uncensored", "limited",    "theatrical", "imax",      "dc",         "3d",
		"hybrid",      "dirfix",     "nfofix",     "samplefix",  "syncfix",    "subfix",    "prooffix",   "rerip",
		"readnfo",     "ws",         "fs",         "docu",       "doku",       "stv",       "dsr",        "hlg",
		"dovi",        "sdr",        "ddp5",       "ddp2",       "dd5",        "dd2",       "atmos",      "truehd",
		"dtshd",       "opus",       "aac2",       "hdtvrip",    "webhd",      "uhd2bd",    "1080i",      "anime",
		"alternative", "criterion",  "openmatte",  "restored",   "colorized",  "pal",       "ntsc",       "dvb",
		"retail",      "svcd",       "cz",         "ahdtv",      "tvrip",      "dsrip",
	};
	return mn_in_list(t, words, sizeof words / sizeof words[0]);
}

typedef struct mn_episode
{
	int32_t season;
	int32_t episode;
	int32_t episode_of;
} mn_episode;

static bool mn_match_sxxeyy(dd_string t, mn_episode* out)
{
	if (t.len == 0 || mn_lower(t.p[0]) != 's')
	{
		return false;
	}
	size_t i = 1;
	const int32_t season = mn_read_number(t, &i, 4);
	if (season < 0 || i >= t.len || mn_lower(t.p[i]) != 'e')
	{
		return false;
	}
	++i;
	const int32_t episode = mn_read_number(t, &i, 4);
	if (episode < 0)
	{
		return false;
	}
	while (i < t.len)
	{
		if (t.p[i] == '-')
		{
			++i;
		}
		if (i >= t.len || mn_lower(t.p[i]) != 'e')
		{
			return false;
		}
		++i;
		if (mn_read_number(t, &i, 4) < 0)
		{
			return false;
		}
	}
	out->season = season;
	out->episode = episode;
	out->episode_of = 0;
	return true;
}

static bool mn_match_part_of(dd_string t, mn_episode* out)
{
	size_t i = 0;
	const int32_t episode = mn_read_number(t, &i, 3);
	if (episode < 0 || i + 2 > t.len || mn_lower(t.p[i]) != 'o' || mn_lower(t.p[i + 1]) != 'f')
	{
		return false;
	}
	i += 2;
	const int32_t of = mn_read_number(t, &i, 3);
	if (of < 0 || i != t.len || episode == 0 || episode > of || of > 255)
	{
		return false;
	}
	out->season = 0;
	out->episode = episode;
	out->episode_of = of;
	return true;
}

static bool mn_match_season_x(dd_string t, mn_episode* out)
{
	size_t i = 0;
	const int32_t season = mn_read_number(t, &i, 2);
	if (season < 0 || i >= t.len || mn_lower(t.p[i]) != 'x')
	{
		return false;
	}
	++i;
	const int32_t episode = mn_read_number(t, &i, 3);
	if (episode <= 0 || episode > 255 || i != t.len)
	{
		return false;
	}
	out->season = season;
	out->episode = episode;
	out->episode_of = 0;
	return true;
}

static bool mn_match_bare_episode(dd_string t, mn_episode* out)
{
	if (t.len == 0 || mn_lower(t.p[0]) != 'e')
	{
		return false;
	}
	size_t i = 1;
	const int32_t episode = mn_read_number(t, &i, 4);
	if (episode <= 0 || i != t.len)
	{
		return false;
	}
	out->season = 0;
	out->episode = episode;
	out->episode_of = 0;
	return true;
}

static bool mn_parse_episode(dd_string t, mn_episode* out)
{
	return mn_match_sxxeyy(t, out) || mn_match_part_of(t, out) || mn_match_season_x(t, out) ||
	       mn_match_bare_episode(t, out);
}

static bool mn_is_episode_like(dd_string w, bool require_s)
{
	size_t i = 0;
	if (i < w.len && mn_lower(w.p[i]) == 's')
	{
		++i;
	}
	else if (require_s)
	{
		return false;
	}
	const size_t first = i;
	while (i < w.len && mn_is_digit(w.p[i]))
	{
		++i;
	}
	if (i == first || i >= w.len)
	{
		return false;
	}
	const uint8_t marker = mn_lower(w.p[i]);
	if (marker != 'e' && (marker != 'x' || require_s))
	{
		return false;
	}
	const size_t second = ++i;
	while (i < w.len && mn_is_digit(w.p[i]))
	{
		++i;
	}
	return i > second && i == w.len;
}

static bool mn_is_dotted_letters(dd_string w)
{
	if (w.len < 3 || (w.len % 2u) == 0u)
	{
		return false;
	}
	for (size_t i = 0; i < w.len; ++i)
	{
		if ((i % 2u) == 0u ? !mn_is_letter(w.p[i]) : w.p[i] != '.')
		{
			return false;
		}
	}
	return true;
}

static bool mn_is_pre_title_stop(dd_string t)
{
	return dd_string_eq(t, df_cs("(")) || dd_string_eq(t, df_cs("[")) || dd_string_eq(t, df_cs("-"));
}

static bool mn_is_sep(dd_string t, char c)
{
	return t.len == 1 && t.p[0] == (uint8_t)c;
}

static dd_string mn_arena_join2(dd_arena* a, dd_string left, char sep, dd_string right)
{
	const size_t total = left.len + 1u + right.len;
	uint8_t* p = (uint8_t*)dd_arena_alloc(a, total, 1);
	if (p == NULL)
	{
		return left;
	}
	memcpy(p, left.p, left.len);
	p[left.len] = (uint8_t)sep;
	memcpy(p + left.len + 1u, right.p, right.len);
	return dd_string_make(p, total);
}

static void mn_tokens(dd_string name, dd_arena* arena, df_array* out_tokens)
{
	df_array parts;
	df_array_init(&parts, sizeof(dd_string));

	size_t start = 0;
	size_t i = 0;
	while (i < name.len)
	{
		const uint8_t c = name.p[i];
		size_t separator = 0;
		if (mn_is_space(c))
		{
			separator = 1;
			while (i + separator < name.len && mn_is_space(name.p[i + separator]))
			{
				++separator;
			}
		}
		else if (c == '_' || c == '-' || c == '.' || c == '(' || c == '[' || c == ']' || c == ')')
		{
			separator = 1;
		}
		if (separator == 0)
		{
			++i;
			continue;
		}
		dd_string* s1 = (dd_string*)df_array_push(&parts);
		if (s1 != NULL)
		{
			*s1 = dd_string_make(name.p + start, i - start);
		}
		dd_string* s2 = (dd_string*)df_array_push(&parts);
		if (s2 != NULL)
		{
			*s2 = dd_string_make(name.p + i, separator);
		}
		i += separator;
		start = i;
	}
	dd_string* tail = (dd_string*)df_array_push(&parts);
	if (tail != NULL)
	{
		*tail = dd_string_make(name.p + start, name.len - start);
	}

	const dd_string* p = (const dd_string*)parts.p;
	df_array hyphenated;
	df_array_init(&hyphenated, sizeof(dd_string));
	if (parts.count > 0)
	{
		dd_string* first = (dd_string*)df_array_push(&hyphenated);
		if (first != NULL)
		{
			*first = p[0];
		}
	}
	for (size_t k = 1; k + 1u < parts.count; k += 2u)
	{
		const dd_string separator = p[k];
		const dd_string text = p[k + 1u];
		dd_string* left = (dd_string*)df_array_at(&hyphenated, hyphenated.count - 1u);
		const bool more_follows = k + 2u < parts.count;
		const bool is_tag = mn_is_hard_tag(*left) || mn_is_soft_tag(*left);
		const bool episode_side = mn_is_episode_like(*left, false) || mn_all_digits(text) ||
		                          mn_is_episode_like(text, true);
		if (mn_is_sep(separator, '-') && left->len > 0 && text.len > 0 && more_follows && !is_tag && !episode_side &&
		    !(mn_all_digits(*left) && mn_all_digits(text)))
		{
			*left = mn_arena_join2(arena, *left, '-', text);
		}
		else
		{
			dd_string* s1 = (dd_string*)df_array_push(&hyphenated);
			if (s1 != NULL)
			{
				*s1 = separator;
			}
			dd_string* s2 = (dd_string*)df_array_push(&hyphenated);
			if (s2 != NULL)
			{
				*s2 = text;
			}
		}
	}
	df_array_free(&parts);

	const dd_string* hp = (const dd_string*)hyphenated.p;
	df_array joined;
	df_array_init(&joined, sizeof(dd_string));
	if (hyphenated.count > 0)
	{
		dd_string* first = (dd_string*)df_array_push(&joined);
		if (first != NULL)
		{
			*first = hp[0];
		}
	}
	for (size_t k = 1; k + 1u < hyphenated.count; k += 2u)
	{
		const dd_string separator = hp[k];
		const dd_string text = hp[k + 1u];
		dd_string* left = (dd_string*)df_array_at(&joined, joined.count - 1u);
		size_t last_dot = left->len;
		for (size_t j = left->len; j-- > 0;)
		{
			if (left->p[j] == '.')
			{
				last_dot = j;
				break;
			}
		}
		const dd_string last = (last_dot < left->len)
		                           ? dd_string_make(left->p + last_dot + 1u, left->len - last_dot - 1u)
		                           : *left;
		if (mn_is_sep(separator, '.') && text.len == 1 && mn_is_letter(text.p[0]) && last.len == 1 &&
		    mn_is_letter(last.p[0]) && (left->len == 1 || mn_is_dotted_letters(*left)))
		{
			*left = mn_arena_join2(arena, *left, '.', text);
		}
		else
		{
			dd_string* s1 = (dd_string*)df_array_push(&joined);
			if (s1 != NULL)
			{
				*s1 = separator;
			}
			dd_string* s2 = (dd_string*)df_array_push(&joined);
			if (s2 != NULL)
			{
				*s2 = text;
			}
		}
	}
	df_array_free(&hyphenated);

	const dd_string* jp = (const dd_string*)joined.p;
	for (size_t k = 0; k < joined.count; ++k)
	{
		const dd_string part = jp[k];
		if (part.len == 0 || mn_is_sep(part, '_') || mn_is_sep(part, '.') || mn_is_space(part.p[0]))
		{
			continue;
		}
		dd_string* slot = (dd_string*)df_array_push(out_tokens);
		if (slot != NULL)
		{
			*slot = part;
		}
	}
	df_array_free(&joined);
}

static void mn_build(const df_array* tokens, size_t begin, size_t end, char* out, size_t out_cap)
{
	if (out_cap == 0)
	{
		return;
	}
	size_t len = 0;
	bool brackets = false;
	const dd_string* toks = (const dd_string*)tokens->p;
	for (size_t i = begin; i < end && i < tokens->count; ++i)
	{
		const dd_string t = toks[i];
		if (mn_is_sep(t, '['))
		{
			brackets = true;
		}
		else if (brackets)
		{
			brackets = !mn_is_sep(t, ']');
		}
		else if (mn_is_sep(t, ')'))
		{
			if (len + 1u < out_cap)
			{
				out[len++] = ')';
			}
		}
		else
		{
			if (len > 0 && out[len - 1u] != '(')
			{
				if (len + 1u < out_cap)
				{
					out[len++] = ' ';
				}
			}
			const size_t avail = out_cap - 1u - len;
			const size_t take = t.len < avail ? t.len : avail;
			if (take > 0)
			{
				memcpy(out + len, t.p, take);
				len += take;
			}
		}
	}
	out[len] = '\0';
}

static bool mn_is_trim_char(uint8_t c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r' || c == '-';
}

static void mn_trim(char* buf, size_t cap)
{
	size_t len = strlen(buf);
	size_t start = 0;
	while (start < len && mn_is_trim_char((uint8_t)buf[start]))
	{
		++start;
	}
	while (len > start && mn_is_trim_char((uint8_t)buf[len - 1u]))
	{
		--len;
	}
	if (len == start)
	{
		buf[0] = '\0';
		return;
	}
	const size_t trimmed_len = len - start;
	const size_t take = trimmed_len < cap - 1u ? trimmed_len : cap - 1u;
	memmove(buf, buf + start, take);
	buf[take] = '\0';
}

static bool mn_is_stop(const dd_string* toks, size_t i, bool is_release, size_t marker)
{
	return mn_is_hard_tag(toks[i]) || (is_release && i > marker && mn_is_soft_tag(toks[i]));
}

static size_t mn_first_stop(const dd_string* toks, size_t n, size_t from, bool is_release, size_t marker)
{
	for (size_t i = from; i < n; ++i)
	{
		if (mn_is_stop(toks, i, is_release, marker))
		{
			return i;
		}
	}
	return n;
}

static size_t mn_past_range(const dd_string* toks, size_t n, size_t i, int32_t first_episode)
{
	while (i + 1u < n && mn_is_sep(toks[i], '-'))
	{
		const dd_string next = toks[i + 1u];
		mn_episode e = {0};
		const bool marker = mn_match_sxxeyy(next, &e) || mn_match_bare_episode(next, &e);
		const bool number = !marker && next.len <= 3u && mn_all_digits(next) && mn_to_int(next) > first_episode &&
		                    mn_to_int(next) <= first_episode + 5;
		if (!marker && !number)
		{
			break;
		}
		i += 2u;
	}
	return i;
}

df_media_name_props df_scan_info_from_title(dd_string name)
{
	df_media_name_props result = {0};
	if (name.len == 0)
	{
		return result;
	}

	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 4 * 1024);
	df_array tokens;
	df_array_init(&tokens, sizeof(dd_string));
	mn_tokens(name, &arena, &tokens);

	const dd_string* toks = (const dd_string*)tokens.p;
	const size_t n = tokens.count;

	size_t first_year = n;
	size_t found = n;
	for (size_t i = 0; i < n; ++i)
	{
		if (!result.is_release && (mn_is_hard_tag(toks[i]) || mn_is_strong_tag(toks[i])))
		{
			result.is_release = true;
		}
		if (first_year == n && mn_is_year(toks[i]))
		{
			first_year = i;
		}
		mn_episode dummy = {0};
		const bool is_group = (i + 1u == n && i > 0 && mn_is_sep(toks[i - 1u], '-') && toks[i].len > 1u &&
		                       mn_lower(toks[i].p[0]) == 'e' &&
		                       mn_all_digits(dd_string_make(toks[i].p + 1u, toks[i].len - 1u)));
		if (found == n && mn_parse_episode(toks[i], &dummy) && !is_group)
		{
			found = i;
		}
	}

	const size_t marker = found < first_year ? found : first_year;

	if (found == n)
	{
		const size_t stop = mn_first_stop(toks, n, 0, result.is_release, marker);
		const size_t max_i = n < 2u ? 0u : n - 2u;
		const size_t limit = stop < n ? (max_i < stop ? max_i : stop) : 0u;

		for (size_t i = 1; i < limit; ++i)
		{
			if (!mn_is_year(toks[i]))
			{
				continue;
			}
			const size_t step = (i + 4u < n && mn_is_sep(toks[i + 1u], '-') && mn_is_sep(toks[i + 3u], '-')) ? 2u : 1u;
			const dd_string month = toks[i + step];
			const dd_string day = (i + 2u * step < n) ? toks[i + 2u * step] : df_string_empty();
			if (mn_is_month(month) && mn_is_day(day))
			{
				const size_t title_begin = i + 2u * step + 1u;
				mn_build(&tokens, 0, i, result.show, sizeof result.show);
				mn_build(&tokens, title_begin, mn_first_stop(toks, n, title_begin, result.is_release, marker),
				         result.title, sizeof result.title);
				result.year = mn_to_int(toks[i]);
				result.aired_month = mn_to_int(month);
				result.aired_day = mn_to_int(day);
				result.has_episode = true;
				mn_trim(result.title, sizeof result.title);
				mn_trim(result.show, sizeof result.show);
				df_array_free(&tokens);
				dd_arena_free(&arena);
				return result;
			}
		}

		size_t anchor = 0;
		for (size_t i = 1; i < n; ++i)
		{
			if (mn_is_strong_tag(toks[i]))
			{
				anchor = i;
				break;
			}
		}
		for (size_t j = anchor; j-- > 1u;)
		{
			if (!mn_is_year(toks[j]))
			{
				continue;
			}
			size_t title_end = j;
			while (title_end > 0 && mn_is_pre_title_stop(toks[title_end - 1u]))
			{
				--title_end;
			}
			result.year = mn_to_int(toks[j]);
			mn_build(&tokens, 0, title_end, result.title, sizeof result.title);
			mn_trim(result.title, sizeof result.title);
			df_array_free(&tokens);
			dd_arena_free(&arena);
			return result;
		}
	}

	size_t end_show = found;
	while (end_show != 0 && end_show != n && mn_is_sep(toks[end_show - 1u], '-'))
	{
		--end_show;
	}
	if (end_show >= 3u && end_show != n && mn_is_sep(toks[end_show - 1u], ')') && mn_is_year(toks[end_show - 2u]) &&
	    mn_is_sep(toks[end_show - 3u], '('))
	{
		result.year = mn_to_int(toks[end_show - 2u]);
		end_show -= 3u;
	}
	else if (end_show > 1u && end_show != n && mn_is_year(toks[end_show - 1u]))
	{
		result.year = mn_to_int(toks[end_show - 1u]);
		--end_show;
	}

	size_t end_title = mn_first_stop(toks, n, 0, result.is_release, marker);
	while (end_title != 0 && end_title != n && mn_is_pre_title_stop(toks[end_title - 1u]))
	{
		--end_title;
	}

	mn_episode leading = {0};
	if (found != n && found != 0)
	{
		mn_episode ep = {0};
		(void)mn_parse_episode(toks[found], &ep);
		mn_build(&tokens, 0, end_show, result.show, sizeof result.show);
		result.season = ep.season;
		result.episode = ep.episode;
		result.episode_of = ep.episode_of;
		result.has_episode = true;
		mn_build(&tokens, mn_past_range(toks, n, found + 1u, ep.episode), end_title, result.title, sizeof result.title);
	}
	else if (found == 0 && n != 0 && mn_match_sxxeyy(toks[0], &leading))
	{
		result.season = leading.season;
		result.episode = leading.episode;
		result.has_episode = true;
		mn_build(&tokens, mn_past_range(toks, n, 1u, leading.episode), end_title, result.title, sizeof result.title);
	}
	else
	{
		size_t movie_title_end = end_title;
		bool found_year = false;
		if (movie_title_end != 0 && mn_is_year(toks[movie_title_end - 1u]))
		{
			result.year = mn_to_int(toks[movie_title_end - 1u]);
			--movie_title_end;
			found_year = true;
		}
		else if (movie_title_end >= 3u && mn_is_sep(toks[movie_title_end - 1u], ')') &&
		         mn_is_year(toks[movie_title_end - 2u]) && mn_is_sep(toks[movie_title_end - 3u], '('))
		{
			result.year = mn_to_int(toks[movie_title_end - 2u]);
			movie_title_end -= 3u;
			found_year = true;
		}
		else if (end_title != n)
		{
			for (size_t j = movie_title_end; j-- > 1u;)
			{
				if (mn_is_year(toks[j]))
				{
					result.year = mn_to_int(toks[j]);
					movie_title_end = j;
					found_year = true;
					break;
				}
			}
		}
		if ((end_title != n || found_year) && movie_title_end != 0)
		{
			mn_build(&tokens, 0, movie_title_end, result.title, sizeof result.title);
		}
	}

	mn_trim(result.title, sizeof result.title);
	mn_trim(result.show, sizeof result.show);
	df_array_free(&tokens);
	dd_arena_free(&arena);
	return result;
}

typedef struct mn_folder_show_reading
{
	char show[DF_LINE_CAP];
	int32_t season;
	int32_t year;
	bool is_season_folder;
} mn_folder_show_reading;

static mn_folder_show_reading mn_read_show_folder(dd_string folder)
{
	static const char* const season_words[] = {
		"season", "series", "staffel", "saison", "temporada", "stagione", "seizoen",
	};
	static const char* const special_words[] = {"specials", "special", "extras"};

	mn_folder_show_reading result = {0};
	for (size_t i = 0; i < folder.len; ++i)
	{
		if (folder.p[i] == '\\' || folder.p[i] == '/' || folder.p[i] == ':')
		{
			return result;
		}
	}

	df_array words;
	df_array_init(&words, sizeof(dd_string));
	size_t start = 0;
	for (size_t i = 0; i <= folder.len; ++i)
	{
		if (i == folder.len || mn_is_space(folder.p[i]) || folder.p[i] == '.' || folder.p[i] == '_')
		{
			if (i > start)
			{
				dd_string* w = (dd_string*)df_array_push(&words);
				if (w != NULL)
				{
					*w = dd_string_make(folder.p + start, i - start);
				}
			}
			start = i + 1u;
		}
	}

	const dd_string* ws = (const dd_string*)words.p;
	if (words.count == 1u && mn_in_list(ws[0], special_words, sizeof special_words / sizeof special_words[0]))
	{
		result.is_season_folder = true;
		df_array_free(&words);
		return result;
	}

	size_t show_end = words.count;
	for (size_t i = 0; i < words.count; ++i)
	{
		const dd_string w = ws[i];
		if (mn_in_list(w, season_words, sizeof season_words / sizeof season_words[0]) && i + 1u < words.count &&
		    mn_all_digits(ws[i + 1u]) && ws[i + 1u].len <= 4u)
		{
			result.season = mn_to_int(ws[i + 1u]);
			result.is_season_folder = true;
			show_end = i;
			break;
		}
		if (w.len >= 2u && w.len <= 5u && mn_lower(w.p[0]) == 's' &&
		    mn_all_digits(dd_string_make(w.p + 1u, w.len - 1u)))
		{
			result.season = mn_to_int(dd_string_make(w.p + 1u, w.len - 1u));
			result.is_season_folder = true;
			show_end = i;
			break;
		}
	}

	char show_text[DF_LINE_CAP];
	size_t slen = 0;
	for (size_t i = 0; i < show_end; ++i)
	{
		if (slen > 0 && slen + 1u < sizeof show_text)
		{
			show_text[slen++] = ' ';
		}
		const size_t avail = sizeof show_text - 1u - slen;
		const size_t take = ws[i].len < avail ? ws[i].len : avail;
		if (take > 0)
		{
			memcpy(show_text + slen, ws[i].p, take);
			slen += take;
		}
	}
	show_text[slen] = '\0';
	df_array_free(&words);

	if (slen > 0)
	{
		const df_media_name_props parsed = df_scan_info_from_title(dd_string_make((const uint8_t*)show_text, slen));
		if (parsed.title[0] != '\0' && !parsed.has_episode)
		{
			df_text_copy(dd_slice_of(result.show, sizeof result.show), df_cs(parsed.title));
			result.year = parsed.year;
		}
		else
		{
			df_text_copy(dd_slice_of(result.show, sizeof result.show), df_cs(show_text));
		}
		mn_trim(result.show, sizeof result.show);
	}

	return result;
}

df_media_name_props df_scan_info_from_path(dd_string name, dd_string folder, dd_string parent_folder)
{
	df_media_name_props result = df_scan_info_from_title(name);
	if (result.aired_month != 0)
	{
		return result;
	}

	const mn_folder_show_reading here = mn_read_show_folder(folder);
	if (!result.has_episode && here.is_season_folder)
	{
		dd_arena arena;
		dd_arena_init_growable(&arena, df_alloc(), 4 * 1024);
		df_array tokens;
		df_array_init(&tokens, sizeof(dd_string));
		mn_tokens(name, &arena, &tokens);
		const dd_string* toks = (const dd_string*)tokens.p;
		mn_episode leading = {0};
		if (tokens.count > 0 && (mn_match_bare_episode(toks[0], &leading) || mn_match_season_x(toks[0], &leading)))
		{
			size_t title_end = 1u;
			while (title_end < tokens.count && !mn_is_hard_tag(toks[title_end]))
			{
				++title_end;
			}
			memset(&result, 0, sizeof result);
			result.season = leading.season;
			result.episode = leading.episode;
			result.has_episode = true;
			mn_build(&tokens, 1u, title_end, result.title, sizeof result.title);
			mn_trim(result.title, sizeof result.title);
		}
		df_array_free(&tokens);
		dd_arena_free(&arena);
	}

	if (!result.has_episode)
	{
		return result;
	}

	const bool needs_show = result.show[0] == '\0';
	const bool needs_season = result.season == 0 && result.episode_of == 0;
	if (!needs_show && !needs_season)
	{
		return result;
	}

	char show[DF_LINE_CAP];
	df_text_copy(dd_slice_of(show, sizeof show), df_cs(here.show));
	int32_t year = here.year;
	if (show[0] == '\0' && here.is_season_folder)
	{
		const mn_folder_show_reading above = mn_read_show_folder(parent_folder);
		df_text_copy(dd_slice_of(show, sizeof show), df_cs(above.show));
		year = above.year;
	}
	if (needs_show && show[0] != '\0')
	{
		df_text_copy(dd_slice_of(result.show, sizeof result.show), df_cs(show));
		if (result.year == 0)
		{
			result.year = year;
		}
	}
	if (needs_season && here.season != 0)
	{
		result.season = here.season;
	}
	return result;
}

static bool mn_text_has_domain(dd_string text)
{
	static const char* const domains[] = {
		"com", "net", "org", "info", "biz",  "xyz",    "to",   "cc",  "tv",
		"ws",  "ru",  "me",  "io",   "club", "online", "site", "top",
	};
	for (size_t i = 0; i + 4u <= text.len; ++i)
	{
		if (mn_lower(text.p[i]) == 'w' && mn_lower(text.p[i + 1u]) == 'w' && mn_lower(text.p[i + 2u]) == 'w' &&
		    text.p[i + 3u] == '.')
		{
			return true;
		}
	}
	for (size_t i = 1u; i < text.len; ++i)
	{
		if (text.p[i] != '.' || !(mn_is_letter(text.p[i - 1u]) || mn_is_digit(text.p[i - 1u])))
		{
			continue;
		}
		size_t end = i + 1u;
		while (end < text.len && mn_is_letter(text.p[end]))
		{
			++end;
		}
		const bool after_ok = (end == text.len) || !(mn_is_letter(text.p[end]) || mn_is_digit(text.p[end]));
		if (end > i + 1u && after_ok &&
		    mn_in_list(dd_string_make(text.p + i + 1u, end - i - 1u), domains, sizeof domains / sizeof domains[0]))
		{
			return true;
		}
	}
	return false;
}

static bool mn_is_release_text(dd_string text, dd_string file_name, bool is_title)
{
	if (text.len == 0)
	{
		return false;
	}
	if (df_text_ieq(txt_str_trim(text), file_name))
	{
		return true;
	}
	if (mn_text_has_domain(text))
	{
		return true;
	}

	dd_arena arena;
	dd_arena_init_growable(&arena, df_alloc(), 4 * 1024);
	df_array tokens;
	df_array_init(&tokens, sizeof(dd_string));
	mn_tokens(text, &arena, &tokens);
	const dd_string* toks = (const dd_string*)tokens.p;

	bool result = false;
	for (size_t i = 0; i < tokens.count; ++i)
	{
		const dd_string t = toks[i];
		if ((mn_is_strong_tag(t) && !df_text_ieq(t, df_cs("uhd")) && !df_text_ieq(t, df_cs("4k"))) ||
		    mn_is_dimensions(t))
		{
			result = true;
			break;
		}
	}

	if (!result && is_title)
	{
		mn_episode e = {0};
		for (size_t i = 0; i < tokens.count; ++i)
		{
			const dd_string t = toks[i];
			if (mn_match_sxxeyy(t, &e) || mn_match_season_x(t, &e) || mn_match_part_of(t, &e))
			{
				result = true;
				break;
			}
		}
	}

	if (!result && is_title && memchr(text.p, ' ', text.len) == NULL)
	{
		int32_t words = 0;
		int32_t long_words = 0;
		size_t start = 0;
		for (size_t i = 0; i <= text.len; ++i)
		{
			if (i == text.len || text.p[i] == '.')
			{
				const size_t part_len = i - start;
				if (part_len > 0)
				{
					++words;
					if (part_len > 1u)
					{
						++long_words;
					}
				}
				start = i + 1u;
			}
		}
		if (words >= 3 && long_words >= 2)
		{
			result = true;
		}
	}

	if (!result && is_title && text.len >= 3u)
	{
		size_t dash = text.len;
		for (size_t i = text.len - 2u; i-- > 0;)
		{
			if (text.p[i] == ' ' && text.p[i + 1u] == '-' && text.p[i + 2u] == ' ')
			{
				dash = i;
				break;
			}
		}
		if (dash < text.len)
		{
			const dd_string group = txt_str_trim(dd_string_make(text.p + dash + 3u, text.len - dash - 3u));
			if (group.len > 1u && memchr(group.p, ' ', group.len) == NULL)
			{
				df_array name_toks;
				df_array_init(&name_toks, sizeof(dd_string));
				mn_tokens(file_name, &arena, &name_toks);
				const dd_string* ntoks = (const dd_string*)name_toks.p;
				size_t first_tag = name_toks.count;
				for (size_t i = 0; i < name_toks.count; ++i)
				{
					if (mn_is_hard_tag(ntoks[i]) || mn_is_strong_tag(ntoks[i]))
					{
						first_tag = i;
						break;
					}
				}
				for (size_t i = first_tag; i < name_toks.count; ++i)
				{
					if (df_text_ieq(ntoks[i], group))
					{
						result = true;
						break;
					}
				}
				df_array_free(&name_toks);
			}
		}
	}

	df_array_free(&tokens);
	dd_arena_free(&arena);
	return result;
}

void df_derive_name_values(df_item_metadata* md, dd_string name, dd_string folder, dd_string parent_folder,
                           df_library_kind library)
{
	if (md == NULL)
	{
		return;
	}

	df_item_details details = *df_item_details_of(md);
	if ((md->from_name & DF_FROM_NAME_SHOW) != 0)
	{
		details.show = df_interned_empty();
	}
	if ((md->from_name & DF_FROM_NAME_TITLE) != 0)
	{
		md->title = df_interned_empty();
	}
	if ((md->from_name & DF_FROM_NAME_YEAR) != 0)
	{
		md->year = 0;
	}
	if ((md->from_name & DF_FROM_NAME_SEASON) != 0)
	{
		details.season = 0;
	}
	if ((md->from_name & DF_FROM_NAME_EPISODE) != 0)
	{
		details.episode = (df_xy16){0, 0};
	}
	if (df_date_pack_has_source(&md->dates, DF_DATE_SOURCE_FILE_NAME))
	{
		md->dates = df_date_pack_without(&md->dates, DF_DATE_SOURCE_FILE_NAME);
	}
	md->from_name = 0;
	md->kind = DF_MEDIA_KIND_NONE;
	md->is_special = false;

	const df_media_name_props props = df_scan_info_from_path(name, folder, parent_folder);

	const bool title_is_name = df_interned_text(md->title).len > 0 &&
	                           df_text_ieq(txt_str_trim(df_interned_text(md->title)), name);
	const bool name_says_more = props.title[0] != '\0' || props.has_episode || props.is_release;
	if (title_is_name ? name_says_more : mn_is_release_text(df_interned_text(md->title), name, true))
	{
		md->title = df_interned_empty();
	}
	if (mn_is_release_text(df_interned_text(details.comment), name, false))
	{
		details.comment = df_interned_empty();
	}

	if (df_interned_text(details.show).len == 0 && props.show[0] != '\0')
	{
		details.show = df_interned_of(df_cs(props.show));
		md->from_name |= DF_FROM_NAME_SHOW;
	}
	if (df_interned_text(md->title).len == 0 && props.title[0] != '\0')
	{
		md->title = df_interned_of(df_cs(props.title));
		md->from_name |= DF_FROM_NAME_TITLE;
	}
	if (md->year == 0 && props.year != 0)
	{
		md->year = (uint16_t)props.year;
		md->from_name |= DF_FROM_NAME_YEAR;
	}
	if (details.season == 0 && props.season != 0)
	{
		details.season = (uint16_t)props.season;
		md->from_name |= DF_FROM_NAME_SEASON;
	}
	if (props.has_episode && df_xy16_is_null(details.episode))
	{
		if (props.episode != 0)
		{
			details.episode = df_number_pair(props.episode, props.episode_of);
			md->from_name |= DF_FROM_NAME_EPISODE;
		}
		else if (props.aired_month == 0)
		{
			md->is_special = true;
		}
	}

	df_item_metadata_set_details(md, &details);

	if (library == DF_LIBRARY_KIND_PERSONAL || library == DF_LIBRARY_KIND_MUSIC)
	{
		return;
	}

	const bool is_episode = props.has_episode ||
	                        (df_interned_text(details.show).len > 0 && !df_xy16_is_null(details.episode));
	const bool is_film = !is_episode && (library == DF_LIBRARY_KIND_FILMS_TV || (props.is_release && md->year != 0) ||
	                                     df_date_pack_has_source(&md->dates, DF_DATE_SOURCE_MEDIA_MANAGER));

	if (is_episode)
	{
		md->kind = DF_MEDIA_KIND_EPISODE;
		if (props.aired_month != 0)
		{
			const txt_day d = {props.year, props.aired_month, props.aired_day, 0, 0, 0};
			const txt_date aired = txt_date_from_day(d);
			const int64_t best = df_date_pack_best(&md->dates);
			const txt_date best_d = {(uint64_t)best};
			if (aired.intervals != 0 && (best == 0 || txt_date_to_days(best_d) != txt_date_to_days(aired)))
			{
				df_date_pack_add(&md->dates, DF_DATE_SOURCE_FILE_NAME, (int64_t)aired.intervals, 0);
			}
		}
	}
	else if (is_film)
	{
		md->kind = DF_MEDIA_KIND_FILM;
		if (md->year > 1800 && md->year < 2100)
		{
			const int64_t best = df_date_pack_best(&md->dates);
			const txt_day best_day = txt_date_to_day((txt_date){(uint64_t)best});
			if (best == 0 || best_day.year != (int32_t)md->year)
			{
				const txt_day yday = {(int32_t)md->year, 1, 1, 0, 0, 0};
				const txt_date yd = txt_date_from_day(yday);
				if (yd.intervals != 0)
				{
					df_date_pack_add(&md->dates, DF_DATE_SOURCE_FILE_NAME, (int64_t)yd.intervals, 0);
				}
			}
		}
	}
}
