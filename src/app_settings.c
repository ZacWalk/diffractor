// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Application settings persistence. Reads and writes user preferences in the settings store,
// including display options, import/sync settings, and collection configuration,
// and says where settings and the rebuildable caches live: the user's own, or a Debug run's -profile.

#include "app_settings.h"

#include "app.h"
#include "app_command_line.h"
#include "app_version.h"
#include "libdesktop/platform/app.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/known.h"
#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/settings.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/sys/transfer.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/strings.h"
#include "model_items.h"
#include "model_related.h"

#include <stdio.h>

static dd_status add_trimmed_lines(dd_string text, df_array* out_strings);

/* ---- Setting section and key names (exact C++ names for existing user profiles) ------------------------------ */

static const dd_string s_dest_path = DD_STR("dest_path");
static const dd_string s_move = DD_STR("move");
static const dd_string s_import = DD_STR("import");
static const dd_string s_limit = DD_STR("limit");
static const dd_string s_jpg = DD_STR("jpg");
static const dd_string s_png = DD_STR("png");
static const dd_string s_webp = DD_STR("webp");
static const dd_string s_jxl = DD_STR("jxl");
static const dd_string s_avif = DD_STR("avif");
static const dd_string s_limit_dimension = DD_STR("limit_dimension");
static const dd_string s_max = DD_STR("max");
static const dd_string s_start = DD_STR("start");
static const dd_string s_album = DD_STR("album");
static const dd_string s_maximize = DD_STR("maximize");
static const dd_string s_favorite_tags_old = DD_STR("FavoriteTags");
static const dd_string s_favorite_tags = DD_STR("favorite_tags");
static const dd_string s_favorite_tags_initialized = DD_STR("favorite_tags_initialized");
static const dd_string s_out_folder = DD_STR("out_folder");
static const dd_string s_volume = DD_STR("volume");
static const dd_string s_create_originals = DD_STR("create_originals");
static const dd_string s_media_index_first = DD_STR("media_index_first");
static const dd_string s_media_repair = DD_STR("media_repair");
static const dd_string s_confirm_rotate = DD_STR("confirm_rotate");
static const dd_string s_reuse_existing_window = DD_STR("reuse_existing_window");
static const dd_string s_show_rotated = DD_STR("show_rotated");
static const dd_string s_show_results = DD_STR("show_results");
static const dd_string s_check_for_updates = DD_STR("check_for_updates");
static const dd_string s_last_run = DD_STR("last_run");
static const dd_string s_pictures = DD_STR("pictures");
static const dd_string s_index = DD_STR("index");
static const dd_string s_favorite_search = DD_STR("favorite_search");
static const dd_string s_favorite_searches = DD_STR("favorite_searches");
static const dd_string s_version = DD_STR("version");
static const dd_string s_count = DD_STR("count");
static const dd_string s_video = DD_STR("video");
static const dd_string s_music = DD_STR("music");
static const dd_string s_drop_box = DD_STR("dropbox");
static const dd_string s_more = DD_STR("more");
static const dd_string s_library_types = DD_STR("library_types");
static const dd_string s_without_subfolders = DD_STR("without_subfolders");
static const dd_string s_faces = DD_STR("faces");
static const dd_string s_faces_enabled = DD_STR("enabled");
static const dd_string s_faces_photos = DD_STR("photos");
static const dd_string s_faces_videos = DD_STR("videos");
static const dd_string s_faces_paused = DD_STR("paused");
static const dd_string s_faces_groups_width = DD_STR("groups_width");
static const dd_string s_faces_tile_size = DD_STR("tile_size");
static const dd_string s_faces_next_after_naming = DD_STR("next_after_naming");
static const dd_string s_convert = DD_STR("convert");
static const dd_string s_available_version = DD_STR("available_version");
static const dd_string s_available_test_version = DD_STR("available_test_version");
static const dd_string s_first_time = DD_STR("first");
static const dd_string s_collection_read = DD_STR("collection_read");
static const dd_string s_quality = DD_STR("quality");
static const dd_string s_webp_quality = DD_STR("webp_quality");
static const dd_string s_webp_lossless = DD_STR("webp_lossless");
static const dd_string s_jxl_quality = DD_STR("jxl_quality");
static const dd_string s_jxl_lossless = DD_STR("jxl_lossless");
static const dd_string s_avif_quality = DD_STR("avif_quality");
static const dd_string s_avif_lossless = DD_STR("avif_lossless");
static const dd_string s_slideshow_delay = DD_STR("slideshow_delay");
static const dd_string s_seek_step = DD_STR("seek_step");
static const dd_string s_copyright = DD_STR("copyright");
static const dd_string s_creator = DD_STR("creator");
static const dd_string s_album_artist = DD_STR("album_artist");
static const dd_string s_genre = DD_STR("genre");
static const dd_string s_tv_show = DD_STR("tv_show");
static const dd_string s_to = DD_STR("to");
static const dd_string s_subject = DD_STR("subject");
static const dd_string s_message = DD_STR("message");
static const dd_string s_items_scale = DD_STR("items_scale");
static const dd_string s_items_scale_position = DD_STR("items_scale_position");
static const dd_string s_item_splitter = DD_STR("item_splitter");
static const dd_string s_view_splitters = DD_STR("view_splitters");
static const dd_string s_strip_splitter = DD_STR("strip_splitter");
static const dd_string s_auto_play = DD_STR("auto_play");
static const dd_string s_auto_advance = DD_STR("auto_advance");
static const dd_string s_zoom_navigator = DD_STR("zoom_navigator");
static const dd_string s_subtitles = DD_STR("subtitles");
static const dd_string s_subtitle_language = DD_STR("subtitle_language");
static const dd_string s_read_nfo = DD_STR("read_nfo");
static const dd_string s_scale_up = DD_STR("scale_up");
static const dd_string s_update_min = DD_STR("update_min");
static const dd_string s_highlight_large_items = DD_STR("highlight_large_items");
static const dd_string s_sort_dates_descending = DD_STR("sort_dates_descending");
static const dd_string s_stop_at_ends = DD_STR("stop_at_ends");
static const dd_string s_on_this_day_folders = DD_STR("on_this_day_folders");
static const dd_string s_on_this_day_people = DD_STR("on_this_day_people");
static const dd_string s_sort_names_descending = DD_STR("sort_names_descending");
static const dd_string s_sort_sizes_ascending = DD_STR("sort_sizes_ascending");
static const dd_string g_show_navigation_bar = DD_STR("show_nav_bar");
static const dd_string s_show_other_screen = DD_STR("show_other_screen");
static const dd_string s_other_screen = DD_STR("other_screen");
static const dd_string s_other_screen_name = DD_STR("other_screen_name");
static const dd_string s_other_screen_captions = DD_STR("other_screen_captions");
static const dd_string g_detail_items = DD_STR("detail_items");
static const dd_string s_detail_columns = DD_STR("detail_columns");
/* Before each type had columns of its own: read once, to start detail_columns. */
static const dd_string s_hidden_detail_columns = DD_STR("hidden_detail_columns");
static const dd_string s_large_font = DD_STR("large_font");
static const dd_string s_use_gpu = DD_STR("use_gpu");
static const dd_string s_use_d3d11_va = DD_STR("use_d3d11va");
static const dd_string s_use_yuv = DD_STR("use_yuv");
static const dd_string s_send_crash_dumps = DD_STR("send_crash_dumps");
static const dd_string s_show_performance_timings = DD_STR("show_performance_timings");
static const dd_string s_source = DD_STR("source");
static const dd_string s_credit = DD_STR("credit");
static const dd_string s_artist = DD_STR("artist");
static const dd_string s_caption = DD_STR("caption");
static const dd_string s_url = DD_STR("url");
static const dd_string s_set_url = DD_STR("set_url");
static const dd_string s_set_copyright = DD_STR("set_copyright");
static const dd_string s_set_creator = DD_STR("set_creator");
static const dd_string s_set_source = DD_STR("set_source");
static const dd_string s_set_credit = DD_STR("set_credit");
static const dd_string s_set_artist = DD_STR("set_artist");
static const dd_string s_set_caption = DD_STR("set_caption");
static const dd_string s_set_album = DD_STR("set_album");
static const dd_string s_set_album_artist = DD_STR("set_album_artist");
static const dd_string s_set_genre = DD_STR("set_genre");
static const dd_string s_set_tv_show = DD_STR("set_tv_show");
static const dd_string s_set_title = DD_STR("set_title");
static const dd_string s_set_comment = DD_STR("set_comment");
static const dd_string s_set_synopsis = DD_STR("set_synopsis");
static const dd_string s_set_rating = DD_STR("set_rating");
static const dd_string s_set_year = DD_STR("set_year");
static const dd_string s_set_created = DD_STR("set_created");
static const dd_string s_set_date_created = DD_STR("set_date_created");
static const dd_string s_set_episode = DD_STR("set_episode");
static const dd_string s_set_season = DD_STR("set_season");
static const dd_string s_set_track = DD_STR("set_track");
static const dd_string s_set_disk = DD_STR("set_disk");
static const dd_string s_ignore_previous = DD_STR("ignore_previous");
static const dd_string s_skip_non_media = DD_STR("skip_non_media");
static const dd_string s_hidden = DD_STR("hidden");
static const dd_string s_email = DD_STR("email");
static const dd_string s_share = DD_STR("share");
static const dd_string s_rename = DD_STR("rename");
static const dd_string s_collision = DD_STR("collision_policy");
static const dd_string s_template = DD_STR("template");
static const dd_string s_wall_paper = DD_STR("wallpaper");
static const dd_string s_confirm = DD_STR("confirm");
static const dd_string s_repeat = DD_STR("repeat");
static const dd_string s_zip = DD_STR("zip");
static const dd_string s_sidebar = DD_STR("sidebar");
static const dd_string s_show_total_items = DD_STR("show_total_items");
static const dd_string s_show_history = DD_STR("show_history");
static const dd_string s_show_world_map = DD_STR("show_world_map");
static const dd_string s_show_drives = DD_STR("show_drives");
static const dd_string s_show_favorite_searches = DD_STR("show_favorite_searches");
static const dd_string s_show_tags = DD_STR("show_tags");
static const dd_string s_show_ratings = DD_STR("show_ratings");
static const dd_string s_show_labels = DD_STR("show_labels");
static const dd_string s_show_artists = DD_STR("show_artists");
static const dd_string s_show_albums = DD_STR("show_albums");
static const dd_string s_show_genres = DD_STR("show_genres");
static const dd_string s_show_shows = DD_STR("show_shows");
static const dd_string s_history_years = DD_STR("history_years");
static const dd_string s_history_start_year = DD_STR("history_start_year");
static const dd_string s_sidebar_width = DD_STR("width");
static const dd_string s_explore = DD_STR("explore");
static const dd_string s_explore_calendar = DD_STR("calendar");
static const dd_string s_lang = DD_STR("lang");
static const dd_string s_verbose_metadata = DD_STR("verbose_metadata");
static const dd_string s_location_latitude = DD_STR("location_latitude");
static const dd_string s_location_longitude = DD_STR("location_longitude");
static const dd_string s_locate_only_without_location = DD_STR("locate_only_without_location");
static const dd_string s_raw_preview = DD_STR("raw_preview");
static const dd_string s_onedrive_pictures = DD_STR("onedrive_pictures");
static const dd_string s_onedrive_video = DD_STR("onedrive_video");
static const dd_string s_onedrive_music = DD_STR("onedrive_music");
static const dd_string s_set_created_date = DD_STR("set_created_date");
static const dd_string s_sync = DD_STR("sync");
static const dd_string s_local_path = DD_STR("local_path");
static const dd_string s_remote_path = DD_STR("remote_path");
static const dd_string s_sync_collection = DD_STR("sync_collection");
static const dd_string s_sync_local_remote = DD_STR("sync_local_remote");
static const dd_string s_sync_remote_local = DD_STR("sync_remote_local");
static const dd_string s_sync_delete_local = DD_STR("sync_delete_local");
static const dd_string s_sync_delete_remote = DD_STR("sync_delete_remote");
static const dd_string s_custom_folder_structure = DD_STR("dest_folder_structure");
static const dd_string s_rename_different_attributes = DD_STR("rename_different_attributes");
static const dd_string s_source_path = DD_STR("source_path");
static const dd_string s_source_filter = DD_STR("source_filter");
static const dd_string s_show_shadow = DD_STR("show_shadow");
static const dd_string s_last_played_pos = DD_STR("last_played_pos");
static const dd_string s_show_help_tooltips = DD_STR("show_help_tooltips");
static const dd_string s_sound_device = DD_STR("sound_device");

enum
{
	DF_FAVORITE_SEARCHES_VERSION = 1,
	DF_FAVORITE_SEARCH_SLOT_COUNT = 10,
	DF_MAX_FAVORITE_SEARCHES = 10000,
	/* folder | audio | grouped_no_value | archive | retro | other from df_group_key_type */
	DF_DEFAULT_DETAIL_ITEMS = (1u << 0) | (1u << 3) | (1u << 5) | (1u << 6) | (1u << 7) | (1u << 8)
};

static const dd_string christmas_title = DD_STR("Christmas");
static const dd_string christmas_search = DD_STR("original:dec-24 or original:dec-25 or original:dec-26");
static const dd_string christmas_search_before = DD_STR("created: dec.25");

static df_settings settings;
static df_settings* test_settings;
static bool settings_initialized = false;
static bool saved_reuse_existing_window_set = false;
static bool saved_reuse_existing_window = true;
static int32_t item_scale_snaps[DF_ITEM_SCALE_COUNT];
static bool item_scale_snaps_initialized = false;
static bool yuv_textures_allowed_latch = true;

/* -profile: set once, while the command line is read and before anything reads settings or opens the index. */
static char profile_folder_buf[DF_PATH_CAP];
static size_t profile_folder_len = 0;

/* ---- Scale snaps --------------------------------------------------------------------------------------------- */

static int32_t round_f64(double v)
{
	return (int32_t)(v >= 0.0 ? (v + 0.5) : (v - 0.5));
}

static void init_item_scale_snaps(void)
{
	if (item_scale_snaps_initialized)
	{
		return;
	}
	double prime = 5059.0;
	for (int i = 0; i < DF_ITEM_SCALE_COUNT; ++i)
	{
		item_scale_snaps[i] = round_f64(sqrt(prime));
		prime *= 1.3333;
	}
	item_scale_snaps_initialized = true;
}

const int32_t* df_item_scale_snaps(void)
{
	init_item_scale_snaps();
	return item_scale_snaps;
}

static int32_t item_scale_snap_position(int32_t index)
{
	init_item_scale_snaps();
	const int32_t clamped_index = df_clamp_i32(index, 0, DF_ITEM_SCALE_COUNT - 1);
	const int32_t min_dimension = item_scale_snaps[0];
	const int32_t dimension_range = item_scale_snaps[DF_ITEM_SCALE_COUNT - 1] - min_dimension;
	return round_f64((double)(item_scale_snaps[clamped_index] - min_dimension) * DF_ITEM_SCALE_POSITION_MAX /
	                 df_max_i32(1, dimension_range));
}

int32_t df_settings_item_scale_slider_position(const df_settings* self)
{
	return self->item_scale_position < 0 ? item_scale_snap_position(self->item_scale)
	                                     : df_clamp_i32(self->item_scale_position, 0, DF_ITEM_SCALE_POSITION_MAX);
}

int32_t df_settings_item_scale_dimension(const df_settings* self)
{
	init_item_scale_snaps();
	const int32_t min_dimension = item_scale_snaps[0];
	const int32_t dimension_range = item_scale_snaps[DF_ITEM_SCALE_COUNT - 1] - min_dimension;
	return min_dimension + round_f64((double)df_settings_item_scale_slider_position(self) * dimension_range /
	                                 DF_ITEM_SCALE_POSITION_MAX);
}

void df_settings_set_item_scale_position(df_settings* self, int32_t position)
{
	self->item_scale_position = df_clamp_i32(position, 0, DF_ITEM_SCALE_POSITION_MAX);
	self->item_scale = 0;
	for (int32_t index = 1; index < DF_ITEM_SCALE_COUNT; ++index)
	{
		const int32_t d_idx = item_scale_snap_position(index) - self->item_scale_position;
		const int32_t d_cur = item_scale_snap_position(self->item_scale) - self->item_scale_position;
		const int32_t abs_idx = d_idx < 0 ? -d_idx : d_idx;
		const int32_t abs_cur = d_cur < 0 ? -d_cur : d_cur;
		if (abs_idx < abs_cur)
		{
			self->item_scale = index;
		}
	}
}

void df_settings_step_item_scale(df_settings* self, int32_t direction, bool wrap)
{
	if (direction == 0)
	{
		return;
	}
	const int32_t current = self->item_scale_position < 0 ? item_scale_snap_position(self->item_scale)
	                                                      : self->item_scale_position;
	if (direction > 0)
	{
		for (int32_t index = 0; index < DF_ITEM_SCALE_COUNT; ++index)
		{
			const int32_t position = item_scale_snap_position(index);
			if (position > current)
			{
				self->item_scale = index;
				self->item_scale_position = position;
				return;
			}
		}
		if (!wrap)
		{
			return;
		}
		self->item_scale = 0;
	}
	else
	{
		for (int32_t index = DF_ITEM_SCALE_COUNT - 1; index >= 0; --index)
		{
			const int32_t position = item_scale_snap_position(index);
			if (position < current)
			{
				self->item_scale = index;
				self->item_scale_position = position;
				return;
			}
		}
		if (!wrap)
		{
			return;
		}
		self->item_scale = DF_ITEM_SCALE_COUNT - 1;
	}

	self->item_scale_position = item_scale_snap_position(self->item_scale);
}

/* ---- View splitters and detail display ----------------------------------------------------------------------- */

static int32_t view_splitter_index(df_view_type view)
{
	switch (view)
	{
	case DF_VIEW_TYPE_EDIT: return 0;
	case DF_VIEW_TYPE_RENAME: return 1;
	case DF_VIEW_TYPE_BATCH: return 2;
	case DF_VIEW_TYPE_IMPORT: return 3;
	case DF_VIEW_TYPE_SYNC: return 4;
	case DF_VIEW_TYPE_LOCATE: return 5;
	case DF_VIEW_TYPE_TAGS: return 6;
	case DF_VIEW_TYPE_FACES: return 7;
	case DF_VIEW_TYPE_MOVIE: return 8;
	case DF_VIEW_TYPE_NONE:
	case DF_VIEW_TYPE_ITEMS:
	case DF_VIEW_TYPE_MEDIA:
	case DF_VIEW_TYPE_EXPLORE:
	case DF_VIEW_TYPE_OPTIONS: return -1;
	}
	return -1;
}

static const dd_string s_view_splitter_names[DF_VIEW_SPLITTER_COUNT] = {DD_STR("edit"),  DD_STR("rename"),
                                                                        DD_STR("batch"), DD_STR("import"),
                                                                        DD_STR("sync"),  DD_STR("locate"),
                                                                        DD_STR("tags"),  DD_STR("faces"),
                                                                        DD_STR("movie")};

int32_t df_settings_view_splitter(const df_settings* self, df_view_type view)
{
	const int32_t index = view_splitter_index(view);
	return index < 0 ? 0 : self->view_splitter_positions[index];
}

bool df_settings_set_view_splitter(df_settings* self, df_view_type view, int32_t pos)
{
	const int32_t index = view_splitter_index(view);
	if (index < 0 || self->view_splitter_positions[index] == pos)
	{
		return false;
	}
	self->view_splitter_positions[index] = pos;
	return true;
}

bool df_settings_is_detail_display(const df_settings* self, uint32_t type)
{
	return (self->detail_items & type) != 0;
}

void df_settings_set_detail_display(df_settings* self, uint32_t type, bool detail)
{
	if (detail)
	{
		self->detail_items |= type;
	}
	else
	{
		self->detail_items &= ~type;
	}
}

/* ---- Defaults and reset -------------------------------------------------------------------------------------- */

static void copy_known_folder(sys_known_folder folder, char* buf, size_t cap)
{
	dd_string out = {0};
	if (sys_known_folder_path(folder, dd_slice_of(buf, cap), &out, NULL) != DD_OK)
	{
		buf[0] = 0;
	}
}

static void push_default_favorite(df_array* favs, dd_string title, dd_string path)
{
	df_favorite_search* entry = (df_favorite_search*)df_array_push(favs);
	if (entry != NULL)
	{
		entry->title = df_intern(title);
		entry->path = df_intern(path);
		entry->heading = false;
	}
}

static void push_known_favorite(df_array* favs, dd_string title, sys_known_folder folder)
{
	char buf[DF_PATH_CAP];
	dd_string path = {0};
	if (sys_known_folder_path(folder, dd_slice_of(buf, sizeof buf), &path, NULL) != DD_OK)
	{
		path = df_string_empty();
	}
	push_default_favorite(favs, title, path);
}

void df_settings_reset(void)
{
	init_item_scale_snaps();

	if (settings.favorite_searches.stride != 0)
	{
		df_array_free(&settings.favorite_searches);
	}
	memset(&settings, 0, sizeof settings);
	df_array_init(&settings.favorite_searches, sizeof(df_favorite_search));
	/* The settings live as long as the process, whichever allocator is installed when they are first read. */
	settings.favorite_searches.alloc = df_alloc_process();

	saved_reuse_existing_window_set = false;
	saved_reuse_existing_window = true;

	df_text_copy(dd_slice_of(settings.language, sizeof settings.language), df_cs("en"));
	settings.reuse_existing_window = true;
	settings.show_rotated = true;
	settings.show_results = true;
	settings.create_originals = true;
	settings.check_for_updates = true;
	settings.send_crash_dumps = true;
	settings.show_hidden = false;
	settings.show_debug_info = false;
	settings.use_gpu = true;
	settings.use_d3d11va = true;
	settings.use_yuv = true;
	settings.confirm_deletions = true;
	settings.confirm_rotations = true;
	settings.first_run_today = true;
	settings.first_run_ever = true;
	settings.repeat = DF_REPEAT_NONE;
	settings.zoom_navigator = DF_ZOOM_NAVIGATOR_MODE_AUTO_HIDE;
	settings.subtitles = DF_SUBTITLE_MODE_FOREIGN;
	settings.read_nfo = false;
	settings.auto_play = true;
	settings.auto_advance = true;
	settings.scale_up = false;
	settings.highlight_large_items = true;
	settings.sort_dates_descending = true;
	settings.sort_names_descending = false;
	settings.sort_sizes_ascending = false;
	settings.show_sidebar = true;
	settings.large_font = false;
	settings.raw_preview = true;
	settings.show_shadow = true;
	settings.last_played_pos = true;
	settings.show_help_tooltips = true;
	settings.default_location.latitude = 51.5255317687988; /* London */
	settings.default_location.longitude = -0.116743430495262;
	settings.detail_items = DF_DEFAULT_DETAIL_ITEMS;

	const txt_day now_day = txt_date_to_day((txt_date){(uint64_t)sys_utc_now()});
	char user_buf[DF_SHORT_TEXT_CAP];
	dd_string user = {0};
	if (sys_user_name(dd_slice_of(user_buf, sizeof user_buf), &user) != DD_OK)
	{
		user = df_string_empty();
	}
	snprintf(settings.copyright_notice, sizeof settings.copyright_notice,
	         "\xC2\xA9 %" PRId32 " %.*s - All Rights Reserved", now_day.year, (int)user.len,
	         user.len > 0 ? (const char*)user.p : "");
	df_text_copy(dd_slice_of(settings.copyright_creator, sizeof settings.copyright_creator), user);
	df_text_copy(dd_slice_of(settings.artist, sizeof settings.artist), user);

	settings.thumbnail_max_dimension.width = 320;
	settings.thumbnail_max_dimension.height = 256;
	settings.media_volume = 1000;
	settings.jpeg_save_quality = 90;
	settings.webp_quality = 70;
	settings.webp_lossless = false;
	settings.jxl_quality = 90;
	settings.jxl_lossless = false;
	settings.avif_quality = 75;
	settings.avif_lossless = false;
	settings.slideshow_delay = 3;
	settings.seek_step = 5;
	settings.item_scale = 5;
	settings.item_scale_position = -1;
	settings.item_splitter_pos = DF_ITEM_SPLITTER_MAX / 2;

	copy_known_folder(SYS_KNOWN_PICTURES, settings.write_folder, sizeof settings.write_folder);

	copy_known_folder(SYS_KNOWN_ONEDRIVE_CAMERA_ROLL, settings.import.source_path, sizeof settings.import.source_path);
	copy_known_folder(SYS_KNOWN_PICTURES, settings.import.destination_path, sizeof settings.import.destination_path);
	df_text_copy(dd_slice_of(settings.import.dest_folder_structure, sizeof settings.import.dest_folder_structure),
	             dd_string_cstr(DF_DEFAULT_CUSTOM_FOLDER_STRUCTURE));
	settings.import.is_move = false;
	settings.import.set_created_date = true;
	settings.import.skip_non_media = true;
	settings.import.rename_different_attributes = true;
	settings.import.collision = DF_COLLISION_SKIP;

	copy_known_folder(SYS_KNOWN_PICTURES, settings.sync.local_path, sizeof settings.sync.local_path);
	{
		char od_buf[DF_PATH_CAP];
		dd_string od_pics = {0};
		if (sys_known_folder_path(SYS_KNOWN_ONEDRIVE_PICTURES, dd_slice_of(od_buf, sizeof od_buf), &od_pics, NULL) ==
		        DD_OK &&
		    od_pics.len > 0)
		{
			size_t combined_len = 0;
			(void)txt_str_combine2(od_pics, df_cs("backup"), df_cs("\\"),
			                       dd_slice_of(settings.sync.remote_path, sizeof settings.sync.remote_path - 1),
			                       &combined_len);
			if (combined_len < sizeof settings.sync.remote_path)
			{
				settings.sync.remote_path[combined_len] = 0;
			}
			else
			{
				settings.sync.remote_path[sizeof settings.sync.remote_path - 1] = 0;
			}
		}
	}
	settings.sync.sync_collection = true;
	settings.sync.sync_local_remote = true;
	settings.sync.sync_remote_local = false;
	settings.sync.sync_delete_local = false;
	settings.sync.sync_delete_remote = false;
	settings.sync.collision = DF_COLLISION_SKIP;

	settings.desktop_background.maximize = true;

	settings.email.zip = false;
	settings.email.convert = true;
	settings.email.limit = true;
	settings.email.max_side = 1024;

	settings.share.zip = false;
	settings.share.convert = false;
	settings.share.limit = false;
	settings.share.max_side = 1024;

	settings.convert.to_jpeg = true;
	settings.convert.to_png = false;
	settings.convert.to_webp = false;
	settings.convert.to_jxl = false;
	settings.convert.to_avif = false;
	settings.convert.limit_dimension = false;
	settings.convert.max_side = 1024;
	settings.convert.jpeg_quality = 90;
	settings.convert.webp_quality = 70;
	settings.convert.webp_lossless = false;
	settings.convert.jxl_quality = 90;
	settings.convert.jxl_lossless = false;
	settings.convert.avif_quality = 75;
	settings.convert.avif_lossless = false;
	settings.convert.collision = DF_COLLISION_BLOCK_RUN;

	settings.sidebar.show_total_items = true;
	settings.sidebar.show_history = true;
	settings.sidebar.show_world_map = true;
	settings.sidebar.show_drives = true;
	settings.sidebar.show_favorite_searches = true;
	settings.sidebar.show_tags = true;
	settings.sidebar.show_ratings = true;
	settings.sidebar.show_labels = true;
	settings.sidebar.show_artists = false;
	settings.sidebar.show_albums = false;
	settings.sidebar.show_genres = false;
	settings.sidebar.show_shows = false;
	settings.sidebar.history_start_year = 0;
	settings.explore.calendar = false;

	settings.collection.pictures = true;
	settings.collection.video = true;
	settings.collection.music = false;
	settings.collection.drop_box = false;
	settings.collection.onedrive_pictures = false;
	settings.collection.onedrive_video = false;
	settings.collection.onedrive_music = false;

	settings.faces.tile_size = DF_FACES_DEFAULT_TILE_SIZE;

	push_default_favorite(&settings.favorite_searches, df_cs("Last 7 days"), df_cs("age: 7"));
	push_default_favorite(&settings.favorite_searches, christmas_title, christmas_search);
	push_known_favorite(&settings.favorite_searches, df_cs("Desktop"), SYS_KNOWN_DESKTOP);
	push_known_favorite(&settings.favorite_searches, df_cs("Downloads"), SYS_KNOWN_DOWNLOADS);
	push_known_favorite(&settings.favorite_searches, df_cs("Pictures"), SYS_KNOWN_PICTURES);
	push_known_favorite(&settings.favorite_searches, df_cs("Videos"), SYS_KNOWN_VIDEO);

	df_text_copy(dd_slice_of(settings.rename.name_template, sizeof settings.rename.name_template), df_cs("Item ###"));
	df_text_copy(dd_slice_of(settings.rename.start_seq, sizeof settings.rename.start_seq), df_cs("1"));
	settings.rename.collision = DF_COLLISION_BLOCK_RUN;

	df_text_copy(dd_slice_of(settings.available_version, sizeof settings.available_version), df_app_version_text());

	settings_initialized = true;
}

df_settings* df_setting(void)
{
	if (test_settings != NULL)
	{
		return test_settings;
	}
	if (!settings_initialized)
	{
		df_settings_reset();
	}
	return &settings;
}

void df_settings_set_test_instance(df_settings* instance)
{
	test_settings = instance;
}

void df_settings_reset_presentation(void)
{
	df_settings* s = df_setting();

	s->show_sidebar = true;
	s->show_other_screen = false;
	memset(&s->sidebar, 0, sizeof s->sidebar);
	s->sidebar.show_total_items = true;
	s->sidebar.show_history = true;
	s->sidebar.show_world_map = true;
	s->sidebar.show_drives = true;
	s->sidebar.show_favorite_searches = true;
	s->sidebar.show_tags = true;
	s->sidebar.show_ratings = true;
	s->sidebar.show_labels = true;
	s->sidebar.show_artists = false;
	s->sidebar.show_albums = false;
	s->sidebar.show_genres = false;
	s->sidebar.show_shows = false;
	s->sidebar.history_start_year = 0;
	s->large_font = false;
	s->show_debug_info = false;
	s->show_shadow = true;
	s->zoom_navigator = DF_ZOOM_NAVIGATOR_MODE_AUTO_HIDE;
	s->item_scale = 5;
	s->item_scale_position = -1;
	s->item_splitter_pos = DF_ITEM_SPLITTER_MAX / 2;
	memset(s->view_splitter_positions, 0, sizeof s->view_splitter_positions);
	s->strip_splitter_pos = 0;
	s->detail_items = DF_DEFAULT_DETAIL_ITEMS;
	s->detail_columns[0] = 0;

	/* Not the defaults: a crash before the first frame is most often the graphics path, and the
	   user cannot turn it off from a window that never appears. use_yuv is left alone: it is a
	   latch only a driver fault clears and no option sets again, so clearing it here disabled YUV
	   textures for good. Turning the GPU off already keeps them out of this session. */
	s->use_gpu = false;
	s->use_d3d11va = false;
}

/* ---- Profile and app folders --------------------------------------------------------------------------------- */

static sys_settings* profile_store;
static uint8_t* profile_store_block;
static size_t profile_store_block_size;
static sys_settings* profile_overlay;
static uint8_t* profile_overlay_block;
static size_t profile_overlay_block_size;

bool df_use_profile_folder(dd_string folder)
{
	df_settings_store_close();
	profile_folder_len = 0;
	const dd_string copied = df_path_copy(dd_slice_of(profile_folder_buf, sizeof profile_folder_buf), folder);
	dd_error error = {0};
	if (copied.len != folder.len || sys_dir_create_chain(copied, &error) != DD_OK)
	{
		return false;
	}
	profile_folder_len = copied.len;
	df_settings_reset();
	return df_settings_store() != NULL;
}

void df_settings_store_close(void)
{
	if (profile_overlay_block != NULL)
	{
		dd_free(df_alloc(), profile_overlay_block, profile_overlay_block_size);
		profile_overlay_block = NULL;
		profile_overlay_block_size = 0;
		profile_overlay = NULL;
	}
	if (profile_store_block != NULL)
	{
		dd_free(df_alloc(), profile_store_block, profile_store_block_size);
		profile_store_block = NULL;
		profile_store_block_size = 0;
		profile_store = NULL;
	}
}

sys_settings* df_settings_store(void)
{
	if (profile_folder_len == 0)
	{
		return pf_settings();
	}
	if (profile_overlay != NULL)
	{
		return profile_overlay;
	}
	if (profile_store == NULL)
	{
		char path_buf[DF_PATH_CAP];
		const dd_string folder = dd_string_make((const uint8_t*)profile_folder_buf, profile_folder_len);
		const dd_string ini_path = df_path_combine(folder, df_cs("diffractor.ini"),
		                                           dd_slice_of((uint8_t*)path_buf, sizeof path_buf));
		const sys_settings_config cfg = {.max_entries = 1024, .max_bytes = 64 * 1024, .alloc = df_alloc()};
		const size_t sz = sys_settings_size(&cfg);
		profile_store_block = dd_alloc(df_alloc(), sz);
		if (profile_store_block == NULL)
		{
			return NULL;
		}
		profile_store_block_size = sz;
		dd_error err = {0};
		dd_status st = sys_settings_open_profile(dd_slice_u8_make(profile_store_block, sz), &cfg, ini_path,
		                                         &profile_store, &err);
		if (st == DD_UNSUPPORTED)
		{
			st = sys_settings_open_ini(dd_slice_u8_make(profile_store_block, sz), &cfg, ini_path, &profile_store, &err);
		}
		if (st != DD_OK)
		{
			dd_free(df_alloc(), profile_store_block, profile_store_block_size);
			profile_store_block = NULL;
			profile_store_block_size = 0;
			profile_store = NULL;
			return NULL;
		}
	}
	const df_command_line* cl = df_command_line_get();
	if (cl->agent.session || cl->agent.tool.len != 0)
	{
		const sys_settings_config cfg = {.max_entries = 1024, .max_bytes = 64 * 1024, .alloc = df_alloc()};
		const size_t sz = sys_settings_size(&cfg);
		profile_overlay_block = dd_alloc(df_alloc(), sz);
		if (profile_overlay_block != NULL)
		{
			profile_overlay_block_size = sz;
			if (sys_settings_open_overlay(dd_slice_u8_make(profile_overlay_block, sz), &cfg, profile_store,
			                              &profile_overlay) == DD_OK)
			{
				return profile_overlay;
			}
			dd_free(df_alloc(), profile_overlay_block, profile_overlay_block_size);
			profile_overlay_block = NULL;
			profile_overlay_block_size = 0;
			profile_overlay = NULL;
		}
	}
	return profile_store;
}

static dd_status copy_profile_folder(dd_slice_u8 storage, dd_string* folder)
{
	if (storage.len <= profile_folder_len)
	{
		return DD_TOO_SMALL;
	}
	*folder = df_text_copy(storage, dd_string_make((const uint8_t*)profile_folder_buf, profile_folder_len));
	return DD_OK;
}

dd_status df_app_cache_folder(dd_slice_u8 storage, dd_string* folder)
{
	if (profile_folder_len > 0)
	{
		return copy_profile_folder(storage, folder);
	}
	return pf_app_data_folder(storage, folder);
}

dd_status df_app_data_folder(dd_slice_u8 storage, dd_string* folder)
{
	if (profile_folder_len > 0)
	{
		return copy_profile_folder(storage, folder);
	}
	return pf_app_data_folder(storage, folder);
}

/* ---- YUV latch ----------------------------------------------------------------------------------------------- */

void df_connect_yuv_latch(void)
{
	yuv_textures_allowed_latch = df_setting()->use_yuv;
}

bool df_yuv_textures_allowed(void)
{
	return yuv_textures_allowed_latch;
}

void df_set_yuv_textures_allowed(bool allowed)
{
	yuv_textures_allowed_latch = allowed;
}

void df_on_yuv_fault(void)
{
	yuv_textures_allowed_latch = false;
	df_setting()->use_yuv = false;
	df_settings_write();
}

static void add_known_root(df_array* folders, sys_known_folder kf)
{
	char buf[DF_PATH_CAP];
	dd_string out = {0};
	if (sys_known_folder_path(kf, dd_slice_of((uint8_t*)buf, sizeof buf), &out, NULL) == DD_OK && out.len > 0)
	{
		dd_string* slot = (dd_string*)df_array_push(folders);
		if (slot != NULL)
		{
			*slot = df_intern(out);
		}
	}
}

df_index_roots df_index_folders(const df_settings_index* collection)
{
	df_index_roots result;
	df_index_roots_init(&result);
	if (collection == NULL)
	{
		return result;
	}

	if (collection->pictures) add_known_root(&result.folders, SYS_KNOWN_PICTURES);
	if (collection->video) add_known_root(&result.folders, SYS_KNOWN_VIDEO);
	if (collection->music) add_known_root(&result.folders, SYS_KNOWN_MUSIC);
	if (collection->drop_box)
	{
		char home_buf[DF_PATH_CAP];
		dd_string home = {0};
		if (sys_known_folder_path(SYS_KNOWN_HOME, dd_slice_of((uint8_t*)home_buf, sizeof home_buf), &home, NULL) ==
		        DD_OK &&
		    home.len > 0)
		{
			char db_buf[DF_PATH_CAP];
			const dd_string db_path = df_path_combine(home, df_cs("Dropbox\\Camera Uploads"),
			                                          dd_slice_of((uint8_t*)db_buf, sizeof db_buf));
			sys_path_state ps;
			if (db_path.len > 0 && sys_path_state_get(db_path, &ps, NULL) == DD_OK && ps.presence == SYS_PRESENCE_FOUND)
			{
				dd_string* slot = (dd_string*)df_array_push(&result.folders);
				if (slot != NULL)
				{
					*slot = df_intern(db_path);
				}
			}
		}
	}
	if (collection->onedrive_pictures) add_known_root(&result.folders, SYS_KNOWN_ONEDRIVE_PICTURES);
	if (collection->onedrive_video) add_known_root(&result.folders, SYS_KNOWN_ONEDRIVE_VIDEO);
	if (collection->onedrive_music) add_known_root(&result.folders, SYS_KNOWN_ONEDRIVE_MUSIC);

	df_parse_more_folders(&result, df_cs(collection->more_folders));
	return result;
}

/* ---- Store helpers ------------------------------------------------------------------------------------------- */

static bool is_valid_collision_policy(uint32_t value)
{
	return value <= (uint32_t)DF_COLLISION_AUTO_RENAME;
}

static bool read_text(const sys_settings* store, dd_string section, dd_string name, char* buf, size_t cap)
{
	uint8_t tmp[DF_TAGS_TEXT_CAP];
	dd_string val = {0};
	size_t needed = 0;
	if (sys_settings_get_text(store, section, name, dd_slice_of(tmp, sizeof tmp), &val, &needed) == DD_OK)
	{
		df_text_copy(dd_slice_of(buf, cap), val);
		return true;
	}
	return false;
}

static bool read_interned(const sys_settings* store, dd_string section, dd_string name, dd_string* out)
{
	uint8_t tmp[DF_PATH_CAP];
	dd_string val = {0};
	size_t needed = 0;
	if (sys_settings_get_text(store, section, name, dd_slice_of(tmp, sizeof tmp), &val, &needed) == DD_OK)
	{
		*out = df_intern(val);
		return true;
	}
	return false;
}

static void write_text(sys_settings* store, dd_string section, dd_string name, const char* buf, size_t cap)
{
	sys_settings_set_text(store, section, name, df_text_of(dd_view_u8_make((const uint8_t*)buf, cap)));
}

/* ---- Read / Write -------------------------------------------------------------------------------------------- */

void df_settings_read(void)
{
	df_settings* s = df_setting();
	const sys_settings* store = df_settings_store();
	if (store == NULL)
	{
		return;
	}

	const dd_string root = df_string_empty();

	sys_settings_get_bool(store, root, s_hidden, &s->show_hidden);
	sys_settings_get_bool(store, root, s_reuse_existing_window, &s->reuse_existing_window);
	saved_reuse_existing_window = s->reuse_existing_window;
	saved_reuse_existing_window_set = true;
	sys_settings_get_bool(store, root, s_show_shadow, &s->show_shadow);
	sys_settings_get_bool(store, root, s_last_played_pos, &s->last_played_pos);
	sys_settings_get_bool(store, root, s_show_help_tooltips, &s->show_help_tooltips);
	sys_settings_get_bool(store, root, s_show_performance_timings, &s->show_debug_info);
	sys_settings_get_bool(store, root, s_use_gpu, &s->use_gpu);
	sys_settings_get_bool(store, root, s_use_d3d11_va, &s->use_d3d11va);
	sys_settings_get_bool(store, root, s_use_yuv, &s->use_yuv);
	sys_settings_get_bool(store, root, s_confirm, &s->confirm_deletions);
	sys_settings_get_bool(store, root, s_confirm_rotate, &s->confirm_rotations);

	{
		uint32_t v = 0;
		if (sys_settings_get_u32(store, root, s_repeat, &v) && df_is_valid_repeat_mode(v))
		{
			s->repeat = (df_repeat_mode)v;
		}
		if (sys_settings_get_u32(store, root, s_zoom_navigator, &v) && df_is_valid_zoom_navigator_mode(v))
		{
			s->zoom_navigator = (df_zoom_navigator_mode)v;
			if (s->zoom_navigator == DF_ZOOM_NAVIGATOR_MODE_PINNED)
			{
				s->zoom_navigator = DF_ZOOM_NAVIGATOR_MODE_AUTO_HIDE;
			}
		}
		if (sys_settings_get_u32(store, root, s_subtitles, &v) && df_is_valid_subtitle_mode(v))
		{
			s->subtitles = (df_subtitle_mode)v;
		}
	}

	read_text(store, root, s_subtitle_language, s->subtitle_language, sizeof s->subtitle_language);
	sys_settings_get_bool(store, root, s_read_nfo, &s->read_nfo);
	sys_settings_get_bool(store, root, s_auto_play, &s->auto_play);
	sys_settings_get_bool(store, root, s_auto_advance, &s->auto_advance);
	sys_settings_get_bool(store, root, s_scale_up, &s->scale_up);
	sys_settings_get_bool(store, root, s_highlight_large_items, &s->highlight_large_items);
	sys_settings_get_bool(store, root, s_sort_dates_descending, &s->sort_dates_descending);
	sys_settings_get_bool(store, root, s_stop_at_ends, &s->stop_at_ends);
	read_text(store, root, s_on_this_day_folders, s->on_this_day_folders, sizeof s->on_this_day_folders);
	read_text(store, root, s_on_this_day_people, s->on_this_day_people, sizeof s->on_this_day_people);
	{
		df_array folders_arr;
		df_array people_arr;
		df_array_init(&folders_arr, sizeof(dd_string));
		df_array_init(&people_arr, sizeof(dd_string));
		const dd_string folders_text = df_text_of(
			dd_view_u8_make((const uint8_t*)s->on_this_day_folders, sizeof s->on_this_day_folders));
		const dd_string people_text = df_text_of(
			dd_view_u8_make((const uint8_t*)s->on_this_day_people, sizeof s->on_this_day_people));
		if (add_trimmed_lines(folders_text, &folders_arr) == DD_OK &&
		    add_trimmed_lines(people_text, &people_arr) == DD_OK)
		{
			df_set_on_this_day_exclusions((dd_view_string){(const dd_string*)folders_arr.p, folders_arr.count},
			                              (dd_view_string){(const dd_string*)people_arr.p, people_arr.count});
		}
		df_array_free(&folders_arr);
		df_array_free(&people_arr);
	}
	sys_settings_get_bool(store, root, s_sort_names_descending, &s->sort_names_descending);
	sys_settings_get_bool(store, root, s_sort_sizes_ascending, &s->sort_sizes_ascending);
	sys_settings_get_bool(store, root, g_show_navigation_bar, &s->show_sidebar);
	sys_settings_get_bool(store, root, s_show_other_screen, &s->show_other_screen);
	read_text(store, root, s_other_screen, s->other_screen, sizeof s->other_screen);
	read_text(store, root, s_other_screen_name, s->other_screen_name, sizeof s->other_screen_name);
	sys_settings_get_bool(store, root, s_other_screen_captions, &s->other_screen_captions);
	sys_settings_get_u32(store, root, g_detail_items, &s->detail_items);
	char hidden_columns[DF_LINE_CAP];
	if (!read_text(store, root, s_detail_columns, s->detail_columns, sizeof s->detail_columns) &&
	    read_text(store, root, s_hidden_detail_columns, hidden_columns, sizeof hidden_columns))
	{
		df_import_hidden_detail_columns(df_cs(hidden_columns));
	}
	sys_settings_get_i32(store, root, s_volume, &s->media_volume);
	sys_settings_get_i32(store, root, s_quality, &s->jpeg_save_quality);
	s->jpeg_save_quality = df_clamp_i32(s->jpeg_save_quality, 1, 100);
	sys_settings_get_i32(store, root, s_webp_quality, &s->webp_quality);
	s->webp_quality = df_clamp_i32(s->webp_quality, 1, 100);
	sys_settings_get_bool(store, root, s_webp_lossless, &s->webp_lossless);
	sys_settings_get_i32(store, root, s_jxl_quality, &s->jxl_quality);
	s->jxl_quality = df_clamp_i32(s->jxl_quality, 1, 100);
	sys_settings_get_bool(store, root, s_jxl_lossless, &s->jxl_lossless);
	sys_settings_get_i32(store, root, s_avif_quality, &s->avif_quality);
	s->avif_quality = df_clamp_i32(s->avif_quality, 1, 100);
	sys_settings_get_bool(store, root, s_avif_lossless, &s->avif_lossless);
	sys_settings_get_i32(store, root, s_slideshow_delay, &s->slideshow_delay);
	s->slideshow_delay = df_clamp_i32(s->slideshow_delay, DF_MIN_SLIDESHOW_DELAY, DF_MAX_SLIDESHOW_DELAY);
	sys_settings_get_i32(store, root, s_seek_step, &s->seek_step);
	s->seek_step = df_clamp_i32(s->seek_step, DF_MIN_SEEK_STEP, DF_MAX_SEEK_STEP);
	sys_settings_get_i32(store, root, s_items_scale, &s->item_scale);
	sys_settings_get_i32(store, root, s_items_scale_position, &s->item_scale_position);
	if (s->item_scale_position < 0)
	{
		s->item_scale_position = item_scale_snap_position(s->item_scale);
	}
	df_settings_set_item_scale_position(s, s->item_scale_position);
	sys_settings_get_i32(store, root, s_item_splitter, &s->item_splitter_pos);

	for (int i = 0; i < DF_VIEW_SPLITTER_COUNT; ++i)
	{
		sys_settings_get_i32(store, s_view_splitters, s_view_splitter_names[i], &s->view_splitter_positions[i]);
	}
	sys_settings_get_i32(store, root, s_strip_splitter, &s->strip_splitter_pos);

	sys_settings_get_i32(store, root, s_update_min, &s->min_show_update_day);
	sys_settings_get_bool(store, root, s_large_font, &s->large_font);
	sys_settings_get_bool(store, root, s_verbose_metadata, &s->verbose_metadata);
	sys_settings_get_bool(store, root, s_raw_preview, &s->raw_preview);
	read_text(store, root, s_lang, s->language, sizeof s->language);
	read_text(store, root, s_sound_device, s->sound_device, sizeof s->sound_device);
	read_text(store, root, s_out_folder, s->write_folder, sizeof s->write_folder);
	sys_settings_get_bool(store, root, s_show_rotated, &s->show_rotated);
	sys_settings_get_bool(store, root, s_show_results, &s->show_results);
	sys_settings_get_bool(store, root, s_create_originals, &s->create_originals);
	sys_settings_get_bool(store, root, s_media_index_first, &s->media_index_first);
	sys_settings_get_bool(store, root, s_media_repair, &s->media_repair);
	sys_settings_get_bool(store, root, s_check_for_updates, &s->check_for_updates);
	sys_settings_get_bool(store, root, s_send_crash_dumps, &s->send_crash_dumps);

	sys_settings_get_f64(store, root, s_location_latitude, &s->default_location.latitude);
	sys_settings_get_f64(store, root, s_location_longitude, &s->default_location.longitude);
	sys_settings_get_bool(store, root, s_locate_only_without_location, &s->locate_only_without_location);

	read_text(store, root, s_available_version, s->available_version, sizeof s->available_version);
	read_text(store, root, s_available_test_version, s->available_test_version, sizeof s->available_test_version);
	read_text(store, root, s_favorite_tags_old, s->favorite_tags, sizeof s->favorite_tags);
	read_text(store, root, s_favorite_tags, s->favorite_tags, sizeof s->favorite_tags);
	sys_settings_get_bool(store, root, s_favorite_tags_initialized, &s->favorite_tags_initialized);

	read_text(store, root, s_copyright, s->copyright_notice, sizeof s->copyright_notice);
	read_text(store, root, s_creator, s->copyright_creator, sizeof s->copyright_creator);
	read_text(store, root, s_source, s->copyright_source, sizeof s->copyright_source);
	read_text(store, root, s_credit, s->copyright_credit, sizeof s->copyright_credit);
	read_text(store, root, s_url, s->copyright_url, sizeof s->copyright_url);
	read_text(store, root, s_artist, s->artist, sizeof s->artist);
	read_text(store, root, s_caption, s->caption, sizeof s->caption);
	read_text(store, root, s_album, s->album, sizeof s->album);
	read_text(store, root, s_album_artist, s->album_artist, sizeof s->album_artist);
	read_text(store, root, s_genre, s->genre, sizeof s->genre);
	read_text(store, root, s_tv_show, s->tv_show, sizeof s->tv_show);

	sys_settings_get_bool(store, root, s_set_copyright, &s->set_copyright_credit);
	sys_settings_get_bool(store, root, s_set_creator, &s->set_copyright_creator);
	sys_settings_get_bool(store, root, s_set_source, &s->set_copyright_source);
	sys_settings_get_bool(store, root, s_set_credit, &s->set_copyright_notice);
	sys_settings_get_bool(store, root, s_set_url, &s->set_copyright_url);
	sys_settings_get_bool(store, root, s_set_artist, &s->set_artist);
	sys_settings_get_bool(store, root, s_set_caption, &s->set_caption);
	sys_settings_get_bool(store, root, s_set_album, &s->set_album);
	sys_settings_get_bool(store, root, s_set_album_artist, &s->set_album_artist);
	sys_settings_get_bool(store, root, s_set_genre, &s->set_genre);
	sys_settings_get_bool(store, root, s_set_tv_show, &s->set_tv_show);
	sys_settings_get_bool(store, root, s_set_title, &s->set_title);
	sys_settings_get_bool(store, root, s_set_comment, &s->set_comment);
	sys_settings_get_bool(store, root, s_set_synopsis, &s->set_synopsis);
	sys_settings_get_bool(store, root, s_set_rating, &s->set_rating);
	sys_settings_get_bool(store, root, s_set_year, &s->set_year);
	sys_settings_get_bool(store, root, s_set_created, &s->set_original);
	sys_settings_get_bool(store, root, s_set_date_created, &s->set_created);
	sys_settings_get_bool(store, root, s_set_episode, &s->set_episode);
	sys_settings_get_bool(store, root, s_set_season, &s->set_season);
	sys_settings_get_bool(store, root, s_set_track, &s->set_track);
	sys_settings_get_bool(store, root, s_set_disk, &s->set_disk);

	{
		int32_t last_run = 0;
		sys_settings_get_i32(store, root, s_last_run, &last_run);
		const txt_date now_date = {(uint64_t)sys_utc_now()};
		s->first_run_today = last_run != (int32_t)txt_date_to_days(now_date);
		sys_settings_get_bool(store, root, s_first_time, &s->first_run_ever);
		/* A profile that ran before this flag was kept is taken to have read its collection then. */
		s->collection_read = last_run != 0;
		sys_settings_get_bool(store, root, s_collection_read, &s->collection_read);
	}

	read_text(store, s_rename, s_template, s->rename.name_template, sizeof s->rename.name_template);
	read_text(store, s_rename, s_start, s->rename.start_seq, sizeof s->rename.start_seq);
	{
		uint32_t v = 0;
		if (sys_settings_get_u32(store, s_rename, s_collision, &v) && is_valid_collision_policy(v))
		{
			s->rename.collision = (df_collision_policy)v;
		}
	}

	read_text(store, s_import, s_source_path, s->import.source_path, sizeof s->import.source_path);
	read_text(store, s_import, s_source_filter, s->import.source_filter, sizeof s->import.source_filter);
	read_text(store, s_import, s_dest_path, s->import.destination_path, sizeof s->import.destination_path);
	sys_settings_get_bool(store, s_import, s_move, &s->import.is_move);
	sys_settings_get_bool(store, s_import, s_set_created_date, &s->import.set_created_date);
	sys_settings_get_bool(store, s_import, s_ignore_previous, &s->import.ignore_previous);
	sys_settings_get_bool(store, s_import, s_skip_non_media, &s->import.skip_non_media);
	read_text(store, s_import, s_custom_folder_structure, s->import.dest_folder_structure,
	          sizeof s->import.dest_folder_structure);
	sys_settings_get_bool(store, s_import, s_rename_different_attributes, &s->import.rename_different_attributes);
	{
		uint32_t v = 0;
		if (sys_settings_get_u32(store, s_import, s_collision, &v) && is_valid_collision_policy(v))
		{
			s->import.collision = (df_collision_policy)v;
		}
	}

	read_text(store, s_sync, s_local_path, s->sync.local_path, sizeof s->sync.local_path);
	read_text(store, s_sync, s_remote_path, s->sync.remote_path, sizeof s->sync.remote_path);
	sys_settings_get_bool(store, s_sync, s_sync_collection, &s->sync.sync_collection);
	sys_settings_get_bool(store, s_sync, s_sync_local_remote, &s->sync.sync_local_remote);
	sys_settings_get_bool(store, s_sync, s_sync_remote_local, &s->sync.sync_remote_local);
	sys_settings_get_bool(store, s_sync, s_sync_delete_local, &s->sync.sync_delete_local);
	sys_settings_get_bool(store, s_sync, s_sync_delete_remote, &s->sync.sync_delete_remote);
	{
		uint32_t v = 0;
		if (sys_settings_get_u32(store, s_sync, s_collision, &v) && is_valid_collision_policy(v))
		{
			s->sync.collision = (df_collision_policy)v;
		}
	}

	sys_settings_get_bool(store, s_wall_paper, s_maximize, &s->desktop_background.maximize);

	sys_settings_get_bool(store, s_convert, s_jpg, &s->convert.to_jpeg);
	sys_settings_get_bool(store, s_convert, s_png, &s->convert.to_png);
	sys_settings_get_bool(store, s_convert, s_webp, &s->convert.to_webp);
	sys_settings_get_bool(store, s_convert, s_jxl, &s->convert.to_jxl);
	sys_settings_get_bool(store, s_convert, s_avif, &s->convert.to_avif);
	sys_settings_get_bool(store, s_convert, s_limit_dimension, &s->convert.limit_dimension);
	sys_settings_get_i32(store, s_convert, s_max, &s->convert.max_side);
	sys_settings_get_i32(store, s_convert, s_quality, &s->convert.jpeg_quality);
	s->convert.jpeg_quality = df_clamp_i32(s->convert.jpeg_quality, 1, 100);
	sys_settings_get_i32(store, s_convert, s_webp_quality, &s->convert.webp_quality);
	s->convert.webp_quality = df_clamp_i32(s->convert.webp_quality, 1, 100);
	sys_settings_get_bool(store, s_convert, s_webp_lossless, &s->convert.webp_lossless);
	sys_settings_get_i32(store, s_convert, s_jxl_quality, &s->convert.jxl_quality);
	s->convert.jxl_quality = df_clamp_i32(s->convert.jxl_quality, 1, 100);
	sys_settings_get_bool(store, s_convert, s_jxl_lossless, &s->convert.jxl_lossless);
	sys_settings_get_i32(store, s_convert, s_avif_quality, &s->convert.avif_quality);
	s->convert.avif_quality = df_clamp_i32(s->convert.avif_quality, 1, 100);
	sys_settings_get_bool(store, s_convert, s_avif_lossless, &s->convert.avif_lossless);
	{
		uint32_t v = 0;
		if (sys_settings_get_u32(store, s_convert, s_collision, &v) && is_valid_collision_policy(v))
		{
			s->convert.collision = (df_collision_policy)v;
		}
	}

	read_text(store, s_email, s_to, s->email.to, sizeof s->email.to);
	read_text(store, s_email, s_subject, s->email.subject, sizeof s->email.subject);
	read_text(store, s_email, s_message, s->email.message, sizeof s->email.message);
	sys_settings_get_bool(store, s_email, s_zip, &s->email.zip);
	sys_settings_get_bool(store, s_email, s_convert, &s->email.convert);
	sys_settings_get_bool(store, s_email, s_limit, &s->email.limit);
	sys_settings_get_i32(store, s_email, s_max, &s->email.max_side);

	sys_settings_get_bool(store, s_share, s_zip, &s->share.zip);
	sys_settings_get_bool(store, s_share, s_convert, &s->share.convert);
	sys_settings_get_bool(store, s_share, s_limit, &s->share.limit);
	sys_settings_get_i32(store, s_share, s_max, &s->share.max_side);

	sys_settings_get_bool(store, s_index, s_pictures, &s->collection.pictures);
	sys_settings_get_bool(store, s_index, s_video, &s->collection.video);
	sys_settings_get_bool(store, s_index, s_music, &s->collection.music);
	sys_settings_get_bool(store, s_index, s_drop_box, &s->collection.drop_box);
	sys_settings_get_bool(store, s_index, s_onedrive_pictures, &s->collection.onedrive_pictures);
	sys_settings_get_bool(store, s_index, s_onedrive_video, &s->collection.onedrive_video);
	sys_settings_get_bool(store, s_index, s_onedrive_music, &s->collection.onedrive_music);
	read_text(store, s_index, s_more, s->collection.more_folders, sizeof s->collection.more_folders);
	read_text(store, s_index, s_library_types, s->collection.library_types, sizeof s->collection.library_types);
	read_text(store, s_index, s_without_subfolders, s->collection.without_subfolders,
	          sizeof s->collection.without_subfolders);

	{
		bool faces_enabled = false;
		sys_settings_get_bool(store, s_faces, s_faces_enabled, &faces_enabled);
		s->faces.photos = faces_enabled;
		s->faces.videos = faces_enabled;
	}
	sys_settings_get_bool(store, s_faces, s_faces_photos, &s->faces.photos);
	sys_settings_get_bool(store, s_faces, s_faces_videos, &s->faces.videos);
	sys_settings_get_bool(store, s_faces, s_faces_paused, &s->faces.paused);
	sys_settings_get_i32(store, s_faces, s_faces_groups_width, &s->faces.groups_width);
	sys_settings_get_i32(store, s_faces, s_faces_tile_size, &s->faces.tile_size);
	s->faces.tile_size = df_clamp_i32(s->faces.tile_size, DF_FACES_MIN_TILE_SIZE, DF_FACES_MAX_TILE_SIZE);
	sys_settings_get_bool(store, s_faces, s_faces_next_after_naming, &s->faces.next_after_naming);

	{
		int32_t favorites_version = 0;
		sys_settings_get_i32(store, s_favorite_searches, s_version, &favorites_version);

		if (favorites_version >= DF_FAVORITE_SEARCHES_VERSION)
		{
			int32_t count = 0;
			sys_settings_get_i32(store, s_favorite_searches, s_count, &count);
			count = df_clamp_i32(count, 0, DF_MAX_FAVORITE_SEARCHES);
			df_array_clear(&s->favorite_searches);

			for (int32_t i = 0; i < count; ++i)
			{
				df_favorite_search* fav = (df_favorite_search*)df_array_push(&s->favorite_searches);
				if (fav == NULL)
				{
					break;
				}
				char key_buf[64];
				snprintf(key_buf, sizeof key_buf, "title%" PRId32, i);
				read_interned(store, s_favorite_searches, dd_string_cstr(key_buf), &fav->title);
				snprintf(key_buf, sizeof key_buf, "path%" PRId32, i);
				read_interned(store, s_favorite_searches, dd_string_cstr(key_buf), &fav->path);
				snprintf(key_buf, sizeof key_buf, "heading%" PRId32, i);
				sys_settings_get_bool(store, s_favorite_searches, dd_string_cstr(key_buf), &fav->heading);
			}
		}
		else
		{
			df_favorite_search slots[DF_FAVORITE_SEARCH_SLOT_COUNT];
			memset(slots, 0, sizeof slots);
			const size_t copy_count = df_min_size(s->favorite_searches.count, DF_FAVORITE_SEARCH_SLOT_COUNT);
			for (size_t i = 0; i < copy_count; ++i)
			{
				const df_favorite_search* src = (const df_favorite_search*)df_array_at(&s->favorite_searches, i);
				slots[i] = *src;
			}

			bool stored = false;
			for (int32_t i = 0; i < DF_FAVORITE_SEARCH_SLOT_COUNT; ++i)
			{
				char key_buf[64];
				snprintf(key_buf, sizeof key_buf, "title%" PRId32, i);
				if (read_interned(store, s_favorite_search, dd_string_cstr(key_buf), &slots[i].title))
				{
					stored = true;
				}
				snprintf(key_buf, sizeof key_buf, "path%" PRId32, i);
				if (read_interned(store, s_favorite_search, dd_string_cstr(key_buf), &slots[i].path))
				{
					stored = true;
				}
			}

			if (stored)
			{
				df_array migrated;
				df_array_init(&migrated, sizeof(df_favorite_search));
				migrated.alloc = s->favorite_searches.alloc;
				const df_favorite_search_view slot_view = {slots, DF_FAVORITE_SEARCH_SLOT_COUNT};
				if (df_favorites_from_slots(slot_view, &migrated) == DD_OK)
				{
					df_array_free(&s->favorite_searches);
					s->favorite_searches = migrated;
				}
				else
				{
					df_array_free(&migrated);
				}
			}
		}
	}

	sys_settings_get_bool(store, s_sidebar, s_show_total_items, &s->sidebar.show_total_items);
	sys_settings_get_bool(store, s_sidebar, s_show_history, &s->sidebar.show_history);
	sys_settings_get_bool(store, s_sidebar, s_show_world_map, &s->sidebar.show_world_map);
	sys_settings_get_bool(store, s_sidebar, s_show_drives, &s->sidebar.show_drives);
	sys_settings_get_bool(store, s_sidebar, s_show_favorite_searches, &s->sidebar.show_favorite_searches);
	sys_settings_get_bool(store, s_sidebar, s_show_tags, &s->sidebar.show_tags);
	sys_settings_get_bool(store, s_sidebar, s_show_ratings, &s->sidebar.show_ratings);
	sys_settings_get_bool(store, s_sidebar, s_show_labels, &s->sidebar.show_labels);
	sys_settings_get_bool(store, s_sidebar, s_show_artists, &s->sidebar.show_artists);
	sys_settings_get_bool(store, s_sidebar, s_show_albums, &s->sidebar.show_albums);
	sys_settings_get_bool(store, s_sidebar, s_show_genres, &s->sidebar.show_genres);
	sys_settings_get_bool(store, s_sidebar, s_show_shows, &s->sidebar.show_shows);
	sys_settings_get_bool(store, s_sidebar, s_favorite_tags, &s->sidebar.show_favorite_tags_only);
	if (!sys_settings_get_i32(store, s_sidebar, s_history_start_year, &s->sidebar.history_start_year))
	{
		int32_t history_years = 0;
		if (sys_settings_get_i32(store, s_sidebar, s_history_years, &history_years) && history_years > 0)
		{
			const txt_day now_day = txt_date_to_day((txt_date){(uint64_t)sys_utc_now()});
			s->sidebar.history_start_year = now_day.year - history_years + 1;
		}
	}
	sys_settings_get_i32(store, s_sidebar, s_sidebar_width, &s->sidebar.width);
	sys_settings_get_bool(store, s_explore, s_explore_calendar, &s->explore.calendar);
}

void df_settings_write(void)
{
	const df_settings* s = df_setting();
	sys_settings* store = df_settings_store();
	if (store == NULL)
	{
		return;
	}

	const dd_string root = df_string_empty();

	sys_settings_set_bool(store, root, s_hidden, s->show_hidden);
	if (!saved_reuse_existing_window_set || saved_reuse_existing_window != s->reuse_existing_window)
	{
		if (sys_settings_set_bool(store, root, s_reuse_existing_window, s->reuse_existing_window))
		{
			saved_reuse_existing_window = s->reuse_existing_window;
			saved_reuse_existing_window_set = true;
		}
		else
		{
			df_log(df_cs("df_settings_write"), df_cs("Could not save the window reuse preference"));
		}
	}
	sys_settings_set_bool(store, root, s_show_shadow, s->show_shadow);
	sys_settings_set_bool(store, root, s_last_played_pos, s->last_played_pos);
	sys_settings_set_bool(store, root, s_show_help_tooltips, s->show_help_tooltips);
	sys_settings_set_bool(store, root, s_show_performance_timings, s->show_debug_info);
	sys_settings_set_bool(store, root, s_use_gpu, s->use_gpu);
	sys_settings_set_bool(store, root, s_use_d3d11_va, s->use_d3d11va);
	sys_settings_set_bool(store, root, s_use_yuv, s->use_yuv);
	sys_settings_set_bool(store, root, s_confirm, s->confirm_deletions);
	sys_settings_set_bool(store, root, s_confirm_rotate, s->confirm_rotations);
	sys_settings_set_u32(store, root, s_repeat, (uint32_t)s->repeat);
	sys_settings_set_u32(store, root, s_zoom_navigator, (uint32_t)s->zoom_navigator);
	sys_settings_set_u32(store, root, s_subtitles, (uint32_t)s->subtitles);
	write_text(store, root, s_subtitle_language, s->subtitle_language, sizeof s->subtitle_language);
	sys_settings_set_bool(store, root, s_read_nfo, s->read_nfo);
	sys_settings_set_bool(store, root, s_auto_play, s->auto_play);
	sys_settings_set_bool(store, root, s_auto_advance, s->auto_advance);
	sys_settings_set_bool(store, root, s_scale_up, s->scale_up);
	sys_settings_set_bool(store, root, s_highlight_large_items, s->highlight_large_items);
	sys_settings_set_bool(store, root, s_sort_dates_descending, s->sort_dates_descending);
	sys_settings_set_bool(store, root, s_stop_at_ends, s->stop_at_ends);
	write_text(store, root, s_on_this_day_folders, s->on_this_day_folders, sizeof s->on_this_day_folders);
	write_text(store, root, s_on_this_day_people, s->on_this_day_people, sizeof s->on_this_day_people);
	sys_settings_set_bool(store, root, s_sort_names_descending, s->sort_names_descending);
	sys_settings_set_bool(store, root, s_sort_sizes_ascending, s->sort_sizes_ascending);
	sys_settings_set_bool(store, root, g_show_navigation_bar, s->show_sidebar);
	sys_settings_set_bool(store, root, s_show_other_screen, s->show_other_screen);
	write_text(store, root, s_other_screen, s->other_screen, sizeof s->other_screen);
	write_text(store, root, s_other_screen_name, s->other_screen_name, sizeof s->other_screen_name);
	sys_settings_set_bool(store, root, s_other_screen_captions, s->other_screen_captions);
	sys_settings_set_u32(store, root, g_detail_items, s->detail_items);
	write_text(store, root, s_detail_columns, s->detail_columns, sizeof s->detail_columns);
	sys_settings_set_i32(store, root, s_volume, s->media_volume);
	sys_settings_set_i32(store, root, s_quality, s->jpeg_save_quality);
	sys_settings_set_i32(store, root, s_webp_quality, s->webp_quality);
	sys_settings_set_bool(store, root, s_webp_lossless, s->webp_lossless);
	sys_settings_set_i32(store, root, s_jxl_quality, s->jxl_quality);
	sys_settings_set_bool(store, root, s_jxl_lossless, s->jxl_lossless);
	sys_settings_set_i32(store, root, s_avif_quality, s->avif_quality);
	sys_settings_set_bool(store, root, s_avif_lossless, s->avif_lossless);
	sys_settings_set_i32(store, root, s_slideshow_delay, s->slideshow_delay);
	sys_settings_set_i32(store, root, s_seek_step, s->seek_step);
	sys_settings_set_i32(store, root, s_items_scale, s->item_scale);
	sys_settings_set_i32(store, root, s_items_scale_position, s->item_scale_position);
	sys_settings_set_i32(store, root, s_item_splitter, s->item_splitter_pos);

	for (int i = 0; i < DF_VIEW_SPLITTER_COUNT; ++i)
	{
		sys_settings_set_i32(store, s_view_splitters, s_view_splitter_names[i], s->view_splitter_positions[i]);
	}
	sys_settings_set_i32(store, root, s_strip_splitter, s->strip_splitter_pos);

	sys_settings_set_i32(store, root, s_update_min, s->min_show_update_day);
	sys_settings_set_bool(store, root, s_large_font, s->large_font);
	sys_settings_set_bool(store, root, s_verbose_metadata, s->verbose_metadata);
	sys_settings_set_bool(store, root, s_raw_preview, s->raw_preview);
	write_text(store, root, s_lang, s->language, sizeof s->language);
	write_text(store, root, s_sound_device, s->sound_device, sizeof s->sound_device);
	write_text(store, root, s_out_folder, s->write_folder, sizeof s->write_folder);
	sys_settings_set_bool(store, root, s_show_rotated, s->show_rotated);
	sys_settings_set_bool(store, root, s_show_results, s->show_results);
	sys_settings_set_bool(store, root, s_create_originals, s->create_originals);
	sys_settings_set_bool(store, root, s_media_index_first, s->media_index_first);
	sys_settings_set_bool(store, root, s_media_repair, s->media_repair);
	sys_settings_set_bool(store, root, s_check_for_updates, s->check_for_updates);
	sys_settings_set_bool(store, root, s_send_crash_dumps, s->send_crash_dumps);
	{
		const txt_date now_date = {(uint64_t)sys_utc_now()};
		sys_settings_set_u32(store, root, s_last_run, txt_date_to_days(now_date));
	}
	sys_settings_set_f64(store, root, s_location_latitude, s->default_location.latitude);
	sys_settings_set_f64(store, root, s_location_longitude, s->default_location.longitude);
	sys_settings_set_bool(store, root, s_locate_only_without_location, s->locate_only_without_location);
	write_text(store, root, s_available_version, s->available_version, sizeof s->available_version);
	write_text(store, root, s_available_test_version, s->available_test_version, sizeof s->available_test_version);
	write_text(store, root, s_favorite_tags, s->favorite_tags, sizeof s->favorite_tags);
	sys_settings_set_bool(store, root, s_favorite_tags_initialized, s->favorite_tags_initialized);
	sys_settings_set_bool(store, root, s_first_time, s->first_run_ever);
	sys_settings_set_bool(store, root, s_collection_read, s->collection_read);
	write_text(store, root, s_copyright, s->copyright_notice, sizeof s->copyright_notice);
	write_text(store, root, s_creator, s->copyright_creator, sizeof s->copyright_creator);
	write_text(store, root, s_source, s->copyright_source, sizeof s->copyright_source);
	write_text(store, root, s_credit, s->copyright_credit, sizeof s->copyright_credit);
	write_text(store, root, s_url, s->copyright_url, sizeof s->copyright_url);
	write_text(store, root, s_artist, s->artist, sizeof s->artist);
	write_text(store, root, s_caption, s->caption, sizeof s->caption);
	write_text(store, root, s_album, s->album, sizeof s->album);
	write_text(store, root, s_album_artist, s->album_artist, sizeof s->album_artist);
	write_text(store, root, s_genre, s->genre, sizeof s->genre);
	write_text(store, root, s_tv_show, s->tv_show, sizeof s->tv_show);

	sys_settings_set_bool(store, root, s_set_copyright, s->set_copyright_credit);
	sys_settings_set_bool(store, root, s_set_creator, s->set_copyright_creator);
	sys_settings_set_bool(store, root, s_set_source, s->set_copyright_source);
	sys_settings_set_bool(store, root, s_set_credit, s->set_copyright_notice);
	sys_settings_set_bool(store, root, s_set_url, s->set_copyright_url);
	sys_settings_set_bool(store, root, s_set_artist, s->set_artist);
	sys_settings_set_bool(store, root, s_set_caption, s->set_caption);
	sys_settings_set_bool(store, root, s_set_album, s->set_album);
	sys_settings_set_bool(store, root, s_set_album_artist, s->set_album_artist);
	sys_settings_set_bool(store, root, s_set_genre, s->set_genre);
	sys_settings_set_bool(store, root, s_set_tv_show, s->set_tv_show);
	sys_settings_set_bool(store, root, s_set_title, s->set_title);
	sys_settings_set_bool(store, root, s_set_comment, s->set_comment);
	sys_settings_set_bool(store, root, s_set_synopsis, s->set_synopsis);
	sys_settings_set_bool(store, root, s_set_rating, s->set_rating);
	sys_settings_set_bool(store, root, s_set_year, s->set_year);
	sys_settings_set_bool(store, root, s_set_created, s->set_original);
	sys_settings_set_bool(store, root, s_set_date_created, s->set_created);
	sys_settings_set_bool(store, root, s_set_episode, s->set_episode);
	sys_settings_set_bool(store, root, s_set_season, s->set_season);
	sys_settings_set_bool(store, root, s_set_track, s->set_track);
	sys_settings_set_bool(store, root, s_set_disk, s->set_disk);

	write_text(store, s_rename, s_template, s->rename.name_template, sizeof s->rename.name_template);
	write_text(store, s_rename, s_start, s->rename.start_seq, sizeof s->rename.start_seq);
	sys_settings_set_u32(store, s_rename, s_collision, (uint32_t)s->rename.collision);

	write_text(store, s_import, s_source_path, s->import.source_path, sizeof s->import.source_path);
	write_text(store, s_import, s_source_filter, s->import.source_filter, sizeof s->import.source_filter);
	write_text(store, s_import, s_dest_path, s->import.destination_path, sizeof s->import.destination_path);
	sys_settings_set_bool(store, s_import, s_move, s->import.is_move);
	sys_settings_set_bool(store, s_import, s_set_created_date, s->import.set_created_date);
	sys_settings_set_bool(store, s_import, s_ignore_previous, s->import.ignore_previous);
	sys_settings_set_bool(store, s_import, s_skip_non_media, s->import.skip_non_media);
	write_text(store, s_import, s_custom_folder_structure, s->import.dest_folder_structure,
	           sizeof s->import.dest_folder_structure);
	sys_settings_set_bool(store, s_import, s_rename_different_attributes, s->import.rename_different_attributes);
	sys_settings_set_u32(store, s_import, s_collision, (uint32_t)s->import.collision);

	write_text(store, s_sync, s_local_path, s->sync.local_path, sizeof s->sync.local_path);
	write_text(store, s_sync, s_remote_path, s->sync.remote_path, sizeof s->sync.remote_path);
	sys_settings_set_bool(store, s_sync, s_sync_collection, s->sync.sync_collection);
	sys_settings_set_bool(store, s_sync, s_sync_local_remote, s->sync.sync_local_remote);
	sys_settings_set_bool(store, s_sync, s_sync_remote_local, s->sync.sync_remote_local);
	sys_settings_set_bool(store, s_sync, s_sync_delete_local, s->sync.sync_delete_local);
	sys_settings_set_bool(store, s_sync, s_sync_delete_remote, s->sync.sync_delete_remote);
	sys_settings_set_u32(store, s_sync, s_collision, (uint32_t)s->sync.collision);

	sys_settings_set_bool(store, s_wall_paper, s_maximize, s->desktop_background.maximize);

	sys_settings_set_bool(store, s_convert, s_jpg, s->convert.to_jpeg);
	sys_settings_set_bool(store, s_convert, s_png, s->convert.to_png);
	sys_settings_set_bool(store, s_convert, s_webp, s->convert.to_webp);
	sys_settings_set_bool(store, s_convert, s_jxl, s->convert.to_jxl);
	sys_settings_set_bool(store, s_convert, s_avif, s->convert.to_avif);
	sys_settings_set_bool(store, s_convert, s_limit_dimension, s->convert.limit_dimension);
	sys_settings_set_i32(store, s_convert, s_max, s->convert.max_side);
	sys_settings_set_i32(store, s_convert, s_quality, s->convert.jpeg_quality);
	sys_settings_set_i32(store, s_convert, s_webp_quality, s->convert.webp_quality);
	sys_settings_set_bool(store, s_convert, s_webp_lossless, s->convert.webp_lossless);
	sys_settings_set_i32(store, s_convert, s_jxl_quality, s->convert.jxl_quality);
	sys_settings_set_bool(store, s_convert, s_jxl_lossless, s->convert.jxl_lossless);
	sys_settings_set_i32(store, s_convert, s_avif_quality, s->convert.avif_quality);
	sys_settings_set_bool(store, s_convert, s_avif_lossless, s->convert.avif_lossless);
	sys_settings_set_u32(store, s_convert, s_collision, (uint32_t)s->convert.collision);

	write_text(store, s_email, s_to, s->email.to, sizeof s->email.to);
	write_text(store, s_email, s_subject, s->email.subject, sizeof s->email.subject);
	write_text(store, s_email, s_message, s->email.message, sizeof s->email.message);
	sys_settings_set_bool(store, s_email, s_zip, s->email.zip);
	sys_settings_set_bool(store, s_email, s_convert, s->email.convert);
	sys_settings_set_bool(store, s_email, s_limit, s->email.limit);
	sys_settings_set_i32(store, s_email, s_max, s->email.max_side);

	sys_settings_set_bool(store, s_share, s_zip, s->share.zip);
	sys_settings_set_bool(store, s_share, s_convert, s->share.convert);
	sys_settings_set_bool(store, s_share, s_limit, s->share.limit);
	sys_settings_set_i32(store, s_share, s_max, s->share.max_side);

	sys_settings_set_bool(store, s_index, s_pictures, s->collection.pictures);
	sys_settings_set_bool(store, s_index, s_video, s->collection.video);
	sys_settings_set_bool(store, s_index, s_music, s->collection.music);
	sys_settings_set_bool(store, s_index, s_drop_box, s->collection.drop_box);
	sys_settings_set_bool(store, s_index, s_onedrive_pictures, s->collection.onedrive_pictures);
	sys_settings_set_bool(store, s_index, s_onedrive_video, s->collection.onedrive_video);
	sys_settings_set_bool(store, s_index, s_onedrive_music, s->collection.onedrive_music);
	write_text(store, s_index, s_more, s->collection.more_folders, sizeof s->collection.more_folders);
	write_text(store, s_index, s_library_types, s->collection.library_types, sizeof s->collection.library_types);
	write_text(store, s_index, s_without_subfolders, s->collection.without_subfolders,
	           sizeof s->collection.without_subfolders);

	/* Kept for a build from before videos were read, which knows face search on or off alone. */
	sys_settings_set_bool(store, s_faces, s_faces_enabled, df_settings_faces_is_on(&s->faces));
	sys_settings_set_bool(store, s_faces, s_faces_photos, s->faces.photos);
	sys_settings_set_bool(store, s_faces, s_faces_videos, s->faces.videos);
	sys_settings_set_bool(store, s_faces, s_faces_paused, s->faces.paused);
	sys_settings_set_i32(store, s_faces, s_faces_groups_width, s->faces.groups_width);
	sys_settings_set_i32(store, s_faces, s_faces_tile_size, s->faces.tile_size);
	sys_settings_set_bool(store, s_faces, s_faces_next_after_naming, s->faces.next_after_naming);

	{
		const int32_t favorite_count = (int32_t)df_min_size(s->favorite_searches.count,
		                                                    (size_t)DF_MAX_FAVORITE_SEARCHES);
		sys_settings_set_i32(store, s_favorite_searches, s_version, DF_FAVORITE_SEARCHES_VERSION);
		sys_settings_set_i32(store, s_favorite_searches, s_count, favorite_count);

		for (int32_t i = 0; i < favorite_count; ++i)
		{
			const df_favorite_search* fav = (const df_favorite_search*)df_array_at(&s->favorite_searches, (size_t)i);
			char key_buf[64];
			snprintf(key_buf, sizeof key_buf, "title%" PRId32, i);
			sys_settings_set_text(store, s_favorite_searches, dd_string_cstr(key_buf), fav->title);
			snprintf(key_buf, sizeof key_buf, "path%" PRId32, i);
			sys_settings_set_text(store, s_favorite_searches, dd_string_cstr(key_buf), fav->path);
			snprintf(key_buf, sizeof key_buf, "heading%" PRId32, i);
			sys_settings_set_bool(store, s_favorite_searches, dd_string_cstr(key_buf), fav->heading);
		}

		/* Kept for a build from before the list, which shows the first ten favourites and knows no headings. */
		int32_t slot = 0;
		for (int32_t i = 0; i < favorite_count && slot < DF_FAVORITE_SEARCH_SLOT_COUNT; ++i)
		{
			const df_favorite_search* fav = (const df_favorite_search*)df_array_at(&s->favorite_searches, (size_t)i);
			if (fav->heading)
			{
				continue;
			}
			char key_buf[64];
			snprintf(key_buf, sizeof key_buf, "title%" PRId32, slot);
			sys_settings_set_text(store, s_favorite_search, dd_string_cstr(key_buf), fav->title);
			snprintf(key_buf, sizeof key_buf, "path%" PRId32, slot);
			sys_settings_set_text(store, s_favorite_search, dd_string_cstr(key_buf), fav->path);
			++slot;
		}
		for (; slot < DF_FAVORITE_SEARCH_SLOT_COUNT; ++slot)
		{
			char key_buf[64];
			snprintf(key_buf, sizeof key_buf, "title%" PRId32, slot);
			sys_settings_set_text(store, s_favorite_search, dd_string_cstr(key_buf), df_string_empty());
			snprintf(key_buf, sizeof key_buf, "path%" PRId32, slot);
			sys_settings_set_text(store, s_favorite_search, dd_string_cstr(key_buf), df_string_empty());
		}
	}

	sys_settings_set_bool(store, s_sidebar, s_show_total_items, s->sidebar.show_total_items);
	sys_settings_set_bool(store, s_sidebar, s_show_history, s->sidebar.show_history);
	sys_settings_set_bool(store, s_sidebar, s_show_world_map, s->sidebar.show_world_map);
	sys_settings_set_bool(store, s_sidebar, s_show_drives, s->sidebar.show_drives);
	sys_settings_set_bool(store, s_sidebar, s_show_favorite_searches, s->sidebar.show_favorite_searches);
	sys_settings_set_bool(store, s_sidebar, s_show_tags, s->sidebar.show_tags);
	sys_settings_set_bool(store, s_sidebar, s_show_ratings, s->sidebar.show_ratings);
	sys_settings_set_bool(store, s_sidebar, s_show_labels, s->sidebar.show_labels);
	sys_settings_set_bool(store, s_sidebar, s_show_artists, s->sidebar.show_artists);
	sys_settings_set_bool(store, s_sidebar, s_show_albums, s->sidebar.show_albums);
	sys_settings_set_bool(store, s_sidebar, s_show_genres, s->sidebar.show_genres);
	sys_settings_set_bool(store, s_sidebar, s_show_shows, s->sidebar.show_shows);
	sys_settings_set_bool(store, s_sidebar, s_favorite_tags, s->sidebar.show_favorite_tags_only);
	sys_settings_set_i32(store, s_sidebar, s_history_start_year, s->sidebar.history_start_year);
	sys_settings_set_i32(store, s_sidebar, s_sidebar_width, s->sidebar.width);
	sys_settings_set_bool(store, s_explore, s_explore_calendar, s->explore.calendar);
}

/* ---- Collection, On this day, Library types, Favorites helpers ----------------------------------------------- */

static bool is_line_sep(uint8_t c)
{
	return c == '\n' || c == '\r';
}

dd_status df_split_collection_folders(dd_string text, dd_slice_string parts, size_t* count)
{
	return txt_str_split(text, true, is_line_sep, parts, count);
}

static dd_status add_trimmed_lines(dd_string text, df_array* out_strings)
{
	size_t start = 0;
	while (start < text.len)
	{
		size_t end = start;
		while (end < text.len && !is_line_sep(text.p[end]))
		{
			++end;
		}
		const dd_string raw = dd_string_make(text.p + start, end - start);
		const dd_string line = txt_str_trim(txt_str_unquote(txt_str_trim(raw)));
		if (line.len > 0)
		{
			dd_string* slot = (dd_string*)df_array_push(out_strings);
			if (slot == NULL)
			{
				return DD_NO_MEMORY;
			}
			*slot = df_intern(line);
		}
		start = end + 1;
	}
	return DD_OK;
}

dd_status df_on_this_day_exclusions_of(const df_settings* s, df_on_this_day_exclusions* out)
{
	if (s == NULL || out == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	memset(out, 0, sizeof *out);

	df_array folders_arr;
	df_array people_arr;
	df_array_init(&folders_arr, sizeof(dd_string));
	df_array_init(&people_arr, sizeof(dd_string));

	const dd_string folders_text = df_text_of(
		dd_view_u8_make((const uint8_t*)s->on_this_day_folders, sizeof s->on_this_day_folders));
	const dd_string people_text = df_text_of(
		dd_view_u8_make((const uint8_t*)s->on_this_day_people, sizeof s->on_this_day_people));

	dd_status st = add_trimmed_lines(folders_text, &folders_arr);
	if (st == DD_OK)
	{
		st = add_trimmed_lines(people_text, &people_arr);
	}
	if (st == DD_OK)
	{
		const size_t total = folders_arr.count + people_arr.count;
		if (total > 0)
		{
			dd_string* arr = (dd_string*)dd_alloc(df_alloc(), total * sizeof(dd_string));
			if (arr == NULL)
			{
				st = DD_NO_MEMORY;
			}
			else
			{
				if (folders_arr.count > 0)
				{
					memcpy(arr, folders_arr.p, folders_arr.count * sizeof(dd_string));
				}
				if (people_arr.count > 0)
				{
					memcpy(arr + folders_arr.count, people_arr.p, people_arr.count * sizeof(dd_string));
				}
				out->folders = (dd_view_string){arr, folders_arr.count};
				out->people = (dd_view_string){arr + folders_arr.count, people_arr.count};
			}
		}
	}

	df_array_free(&folders_arr);
	df_array_free(&people_arr);
	return st;
}

dd_status df_parse_folders_without_subfolders(dd_string text, df_array* out)
{
	size_t start = 0;
	while (start < text.len)
	{
		size_t end = start;
		while (end < text.len && !is_line_sep(text.p[end]))
		{
			++end;
		}
		const dd_string raw = dd_string_make(text.p + start, end - start);
		const dd_string folder = txt_str_trim(txt_str_unquote(txt_str_trim(raw)));
		if (folder.len > 0)
		{
			bool seen = false;
			for (size_t i = 0; i < out->count; ++i)
			{
				const dd_string* existing = (const dd_string*)df_array_at(out, i);
				if (df_text_ieq(*existing, folder))
				{
					seen = true;
					break;
				}
			}
			if (!seen)
			{
				dd_string* slot = (dd_string*)df_array_push(out);
				if (slot == NULL)
				{
					return DD_NO_MEMORY;
				}
				*slot = df_intern(folder);
			}
		}
		start = end + 1;
	}
	return DD_OK;
}

dd_status df_format_folders_without_subfolders(dd_view_string folders, dd_slice_u8 out, size_t* len)
{
	txt_str_out b = txt_str_out_make(out);
	for (size_t i = 0; i < folders.len; ++i)
	{
		if (folders.p[i].len == 0)
		{
			continue;
		}
		if (b.len > 0)
		{
			txt_str_out_byte(&b, '\n');
		}
		txt_str_out_add(&b, folders.p[i]);
	}
	const size_t n = b.len;
	if (len != NULL)
	{
		*len = n;
	}
	if (out.len > 0)
	{
		out.p[n < out.len ? n : out.len - 1] = 0;
	}
	return (txt_str_out_fits(&b) && n < out.len) ? DD_OK : DD_TOO_SMALL;
}

dd_string df_library_kind_key(df_library_kind kind)
{
	switch (kind)
	{
	case DF_LIBRARY_KIND_PERSONAL: return df_cs("personal");
	case DF_LIBRARY_KIND_FILMS_TV: return df_cs("films_tv");
	case DF_LIBRARY_KIND_MUSIC: return df_cs("music");
	case DF_LIBRARY_KIND_AUTOMATIC: break;
	}
	return df_cs("automatic");
}

dd_status df_parse_library_types(dd_string text, df_array* out)
{
	static const df_library_kind kinds[] = {DF_LIBRARY_KIND_PERSONAL, DF_LIBRARY_KIND_FILMS_TV, DF_LIBRARY_KIND_MUSIC};

	size_t start = 0;
	while (start < text.len)
	{
		size_t end = start;
		while (end < text.len && !is_line_sep(text.p[end]))
		{
			++end;
		}
		const dd_string line = dd_string_make(text.p + start, end - start);
		start = end + 1;

		size_t tab = 0;
		while (tab < line.len && line.p[tab] != '\t')
		{
			++tab;
		}
		if (tab == line.len)
		{
			continue;
		}

		const dd_string key = txt_str_trim(dd_string_make(line.p, tab));
		const dd_string folder = txt_str_trim(dd_string_make(line.p + tab + 1, line.len - tab - 1));
		if (folder.len == 0)
		{
			continue;
		}

		for (size_t k = 0; k < sizeof kinds / sizeof kinds[0]; ++k)
		{
			if (df_text_ieq(key, df_library_kind_key(kinds[k])))
			{
				df_library_type_entry* entry = (df_library_type_entry*)df_array_push(out);
				if (entry == NULL)
				{
					return DD_NO_MEMORY;
				}
				entry->folder = df_intern(folder);
				entry->kind = kinds[k];
				break;
			}
		}
	}
	return DD_OK;
}

dd_status df_format_library_types(df_library_type_entry_view kinds, dd_slice_u8 out, size_t* len)
{
	txt_str_out b = txt_str_out_make(out);
	for (size_t i = 0; i < kinds.len; ++i)
	{
		if (kinds.p[i].kind == DF_LIBRARY_KIND_AUTOMATIC || kinds.p[i].folder.len == 0)
		{
			continue;
		}
		if (b.len > 0)
		{
			txt_str_out_byte(&b, '\n');
		}
		txt_str_out_add(&b, df_library_kind_key(kinds.p[i].kind));
		txt_str_out_byte(&b, '\t');
		txt_str_out_add(&b, kinds.p[i].folder);
	}
	if (len != NULL)
	{
		*len = b.len;
	}
	return txt_str_out_fits(&b) ? DD_OK : DD_TOO_SMALL;
}

dd_status df_favorites_from_slots(df_favorite_search_view slots, df_array* out)
{
	for (size_t i = 0; i < slots.len; ++i)
	{
		if (slots.p[i].title.len == 0 && slots.p[i].path.len == 0)
		{
			continue;
		}

		df_favorite_search* fav = (df_favorite_search*)df_array_push(out);
		if (fav == NULL)
		{
			return DD_NO_MEMORY;
		}

		fav->title = df_intern(slots.p[i].title);
		/* The built-in default no one has changed: the photographs taken over Christmas, rather than the files made on
		   Christmas Day. */
		if (dd_string_eq(slots.p[i].title, christmas_title) && dd_string_eq(slots.p[i].path, christmas_search_before))
		{
			fav->path = df_intern(christmas_search);
		}
		else
		{
			fav->path = df_intern(slots.p[i].path);
		}
		fav->heading = false;
	}
	return DD_OK;
}

dd_status df_format_favorite_searches(df_favorite_search_view favorites, dd_slice_u8 out, size_t* len)
{
	txt_str_out b = txt_str_out_make(out);
	for (size_t i = 0; i < favorites.len; ++i)
	{
		if (b.len > 0)
		{
			txt_str_out_byte(&b, '\n');
		}
		if (favorites.p[i].heading)
		{
			txt_str_out_byte(&b, '#');
			if (favorites.p[i].title.len > 0)
			{
				txt_str_out_byte(&b, ' ');
			}
			txt_str_out_add(&b, favorites.p[i].title);
		}
		else
		{
			txt_str_out_byte(&b, '[');
			txt_str_out_add(&b, favorites.p[i].title);
			txt_str_out_add(&b, df_cs("]("));
			txt_str_out_add(&b, favorites.p[i].path);
			txt_str_out_byte(&b, ')');
		}
	}
	if (len != NULL)
	{
		*len = b.len;
	}
	return txt_str_out_fits(&b) ? DD_OK : DD_TOO_SMALL;
}

dd_status df_parse_favorite_searches(dd_string text, df_array* out)
{
	size_t start = 0;
	while (start <= text.len)
	{
		size_t end = start;
		while (end < text.len && !is_line_sep(text.p[end]))
		{
			++end;
		}
		const dd_string line = txt_str_trim(dd_string_make(text.p + start, end - start));
		start = end + 1;

		if (line.len == 0)
		{
			continue;
		}

		/* A heading's # is followed by a space or by nothing, as markdown's is: #holiday is a tag's search. */
		if (line.p[0] == '#')
		{
			size_t words = 0;
			while (words < line.len && line.p[words] == '#')
			{
				++words;
			}
			const dd_string rest = dd_string_make(line.p + words, line.len - words);
			if (rest.len == 0 || txt_str_is_white_space(rest.p[0]))
			{
				df_favorite_search* fav = (df_favorite_search*)df_array_push(out);
				if (fav == NULL)
				{
					return DD_NO_MEMORY;
				}
				fav->title = df_intern(txt_str_trim(rest));
				fav->path = df_string_empty();
				fav->heading = true;
				continue;
			}
		}

		/* The last ]( ends the title, so a title holding brackets of its own reads back as it was written. */
		if (line.p[0] == '[')
		{
			size_t split = line.len;
			for (size_t i = line.len; i >= 2; --i)
			{
				if (line.p[i - 2] == ']' && line.p[i - 1] == '(')
				{
					split = i - 2;
					break;
				}
			}
			if (split < line.len)
			{
				size_t path_len = line.len - (split + 2);
				if (path_len > 0 && line.p[line.len - 1] == ')')
				{
					--path_len;
				}
				df_favorite_search* fav = (df_favorite_search*)df_array_push(out);
				if (fav == NULL)
				{
					return DD_NO_MEMORY;
				}
				fav->title = df_intern(dd_string_make(line.p + 1, split - 1));
				fav->path = df_intern(dd_string_make(line.p + split + 2, path_len));
				fav->heading = false;
				continue;
			}
		}

		df_favorite_search* fav = (df_favorite_search*)df_array_push(out);
		if (fav == NULL)
		{
			return DD_NO_MEMORY;
		}
		const dd_string interned = df_intern(line);
		fav->title = interned;
		fav->path = interned;
		fav->heading = false;
	}
	return DD_OK;
}
