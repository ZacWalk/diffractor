// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Application settings persistence. Reads and writes user preferences in the settings store,
// including display options, import/sync settings, and collection configuration,
// and says where settings and the rebuildable caches live: the user's own, or a Debug run's -profile.

#include "pch.h"

#include "model_items.h"
#include "libdesktop/core/log.h"

static constexpr auto s_dest_path = "dest_path";
static constexpr auto s_move = "move";
static constexpr auto s_import = "import";
static constexpr auto s_limit = "limit";
static constexpr auto s_jpg = "jpg";
static constexpr auto s_png = "png";
static constexpr auto s_webp = "webp";
static constexpr auto s_jxl = "jxl";
static constexpr auto s_avif = "avif";
static constexpr auto s_limit_dimension = "limit_dimension";
static constexpr auto s_max = "max";
static constexpr auto s_start = "start";
static constexpr auto s_album = "album";
static constexpr auto s_maximize = "maximize";
static constexpr auto s_favorite_tags_old = "FavoriteTags";
static constexpr auto s_favorite_tags = "favorite_tags";
static constexpr auto s_favorite_tags_initialized = "favorite_tags_initialized";
static constexpr auto s_out_folder = "out_folder";
static constexpr auto s_volume = "volume";
static constexpr auto s_create_originals = "create_originals";
static constexpr auto s_media_index_first = "media_index_first";
static constexpr auto s_media_repair = "media_repair";
static constexpr auto s_confirm_rotate = "confirm_rotate";
static constexpr auto s_reuse_existing_window = "reuse_existing_window";
static constexpr auto s_show_rotated = "show_rotated";
static constexpr auto s_show_results = "show_results";
static constexpr auto s_check_for_updates = "check_for_updates";
static constexpr auto s_last_run = "last_run";
static constexpr auto s_pictures = "pictures";
static constexpr auto s_index = "index";
static constexpr auto s_favorite_search = "favorite_search";
// The favourites as a list; favorite_search holds the ten slots a profile kept them in before.
static constexpr auto s_favorite_searches = "favorite_searches";
static constexpr auto s_version = "version";
static constexpr auto s_count = "count";
static constexpr auto s_heading = "heading";
static constexpr auto s_video = "video";
static constexpr auto s_music = "music";
static constexpr auto s_drop_box = "dropbox";
static constexpr auto s_title = "title";
static constexpr auto s_path = "path";
static constexpr auto s_more = "more";
static constexpr auto s_library_types = "library_types";
static constexpr auto s_without_subfolders = "without_subfolders";
static constexpr auto s_faces = "faces";
static constexpr auto s_faces_enabled = "enabled";
static constexpr auto s_faces_photos = "photos";
static constexpr auto s_faces_videos = "videos";
static constexpr auto s_faces_paused = "paused";
static constexpr auto s_faces_groups_width = "groups_width";
static constexpr auto s_faces_tile_size = "tile_size";
static constexpr auto s_faces_next_after_naming = "next_after_naming";
static constexpr auto s_convert = "convert";
static constexpr auto s_available_version = "available_version";
static constexpr auto s_available_test_version = "available_test_version";
static constexpr auto s_is_sponsor = "awesome";
static constexpr auto s_first_time = "first";
static constexpr auto s_collection_read = "collection_read";
static constexpr auto s_quality = "quality";
static constexpr auto s_webp_quality = "webp_quality";
static constexpr auto s_webp_lossless = "webp_lossless";
static constexpr auto s_jxl_quality = "jxl_quality";
static constexpr auto s_jxl_lossless = "jxl_lossless";
static constexpr auto s_avif_quality = "avif_quality";
static constexpr auto s_avif_lossless = "avif_lossless";
static constexpr auto s_slideshow_delay = "slideshow_delay";
static constexpr auto s_seek_step = "seek_step";
static constexpr auto s_copyright = "copyright";
static constexpr auto s_creator = "creator";
static constexpr auto s_album_artist = "album_artist";
static constexpr auto s_genre = "genre";
static constexpr auto s_tv_show = "tv_show";
static constexpr auto s_to = "to";
static constexpr auto s_subject = "subject";
static constexpr auto s_message = "message";
static constexpr auto s_items_scale = "items_scale";
static constexpr auto s_items_scale_position = "items_scale_position";
static constexpr auto s_item_splitter = "item_splitter";
static constexpr auto s_view_splitters = "view_splitters";
static constexpr auto s_auto_play = "auto_play";
static constexpr auto s_auto_advance = "auto_advance";
static constexpr auto s_zoom_navigator = "zoom_navigator";
static constexpr auto s_subtitles = "subtitles";
static constexpr auto s_subtitle_language = "subtitle_language";
static constexpr auto s_read_nfo = "read_nfo";
static constexpr auto s_scale_up = "scale_up";
static constexpr auto s_features = "features";
static constexpr auto s_update_min = "update_min";
static constexpr auto s_instantiations = "instantiations";
static constexpr auto s_highlight_large_items = "highlight_large_items";
static constexpr auto s_sort_dates_descending = "sort_dates_descending";
static constexpr auto s_stop_at_ends = "stop_at_ends";
static constexpr auto s_on_this_day_folders = "on_this_day_folders";
static constexpr auto s_on_this_day_people = "on_this_day_people";
static constexpr auto s_sort_names_descending = "sort_names_descending";
static constexpr auto s_sort_sizes_ascending = "sort_sizes_ascending";
static constexpr auto g_show_navigation_bar = "show_nav_bar";
static constexpr auto s_show_other_screen = "show_other_screen";
static constexpr auto s_other_screen = "other_screen";
static constexpr auto s_other_screen_name = "other_screen_name";
static constexpr auto s_other_screen_captions = "other_screen_captions";
static constexpr auto g_detail_items = "detail_items";
static constexpr auto s_large_font = "large_font";
static constexpr auto s_use_gpu = "use_gpu";
static constexpr auto s_use_d3d11_va = "use_d3d11va";
static constexpr auto s_use_yuv = "use_yuv";
static constexpr auto s_send_crash_dumps = "send_crash_dumps";
static constexpr auto s_show_performance_timings = "show_performance_timings";
static constexpr auto s_source = "source";
static constexpr auto s_credit = "credit";
static constexpr auto s_artist = "artist";
static constexpr auto s_caption = "caption";
static constexpr auto s_url = "url";
static constexpr auto s_set_url = "set_url";
static constexpr auto s_set_copyright = "set_copyright";
static constexpr auto s_set_creator = "set_creator";
static constexpr auto s_set_source = "set_source";
static constexpr auto s_set_credit = "set_credit";
static constexpr auto s_set_artist = "set_artist";
static constexpr auto s_set_caption = "set_caption";
static constexpr auto s_set_album = "set_album";
static constexpr auto s_set_album_artist = "set_album_artist";
static constexpr auto s_set_genre = "set_genre";
static constexpr auto s_set_tv_show = "set_tv_show";
static constexpr auto s_set_title = "set_title";
static constexpr auto s_set_comment = "set_comment";
static constexpr auto s_set_synopsis = "set_synopsis";
static constexpr auto s_set_rating = "set_rating";
static constexpr auto s_set_year = "set_year";
static constexpr auto s_set_created = "set_created";
static constexpr auto s_set_date_created = "set_date_created";
static constexpr auto s_set_episode = "set_episode";
static constexpr auto s_set_season = "set_season";
static constexpr auto s_set_track = "set_track";
static constexpr auto s_set_disk = "set_disk";
static constexpr auto s_ignore_previous = "ignore_previous";
static constexpr auto s_hidden = "hidden";
static constexpr auto s_email = "email";
static constexpr auto s_share = "share";
static constexpr auto s_rename = "rename";
static constexpr auto s_collision = "collision_policy";
static constexpr auto s_template = "template";
static constexpr auto s_wall_paper = "wallpaper";
static constexpr auto s_confirm = "confirm";
static constexpr auto s_repeat = "repeat";
static constexpr auto s_zip = "zip";
static constexpr auto s_sidebar = "sidebar";
static constexpr auto s_show_total_items = "show_total_items";
static constexpr auto s_show_history = "show_history";
static constexpr auto s_show_world_map = "show_world_map";
static constexpr auto s_show_drives = "show_drives";
static constexpr auto s_show_favorite_searches = "show_favorite_searches";
static constexpr auto s_show_tags = "show_tags";
static constexpr auto s_show_ratings = "show_ratings";
static constexpr auto s_show_labels = "show_labels";
static constexpr auto s_history_years = "history_years";
static constexpr auto s_history_start_year = "history_start_year";
static constexpr auto s_sidebar_width = "width";
static constexpr auto s_explore = "explore";
static constexpr auto s_explore_calendar = "calendar";
static constexpr auto s_lang = "lang";
static constexpr auto s_verbose_metadata = "verbose_metadata";
static constexpr auto s_location_latitude = "location_latitude";
static constexpr auto s_location_longitude = "location_longitude";
static constexpr auto s_locate_only_without_location = "locate_only_without_location";
static constexpr auto s_raw_preview = "raw_preview";
static constexpr auto s_onedrive_pictures = "onedrive_pictures";
static constexpr auto s_onedrive_video = "onedrive_video";
static constexpr auto s_onedrive_music = "onedrive_music";
static constexpr auto s_set_created_date = "set_created_date";
static constexpr auto s_sync = "sync";
static constexpr auto s_local_path = "local_path";
static constexpr auto s_remote_path = "remote_path";
static constexpr auto s_sync_collection = "sync_collection";
static constexpr auto s_sync_local_remote = "sync_local_remote";
static constexpr auto s_sync_remote_local = "sync_remote_local";
static constexpr auto s_sync_delete_local = "sync_delete_local";
static constexpr auto s_sync_delete_remote = "sync_delete_remote";
static constexpr auto s_custom_folder_structure = "dest_folder_structure";
static constexpr auto s_rename_different_attributes = "rename_different_attributes";
static constexpr auto s_source_path = "source_path";
static constexpr auto s_source_filter = "source_filter";
static constexpr auto s_show_shadow = "show_shadow";
static constexpr auto s_last_played_pos = "last_played_pos";
static constexpr auto s_show_help_tooltips = "show_help_tooltips";
static constexpr auto s_sound_device = "sound_device";

// The favourites as a list are this version; a profile without one holds the ten slots that came before.
static constexpr int favorite_searches_version = 1;
// A build from before the list reads the first ten favourites from the slots it knew.
static constexpr int favorite_search_slot_count = 10;
// More than anyone keeps; it stops a damaged count reading on without end.
static constexpr int max_favorite_searches = 10000;

// Christmas is the photographs taken over it: the Eve, the day and the day after, in any year.
static constexpr auto christmas_title = "Christmas";
static constexpr auto christmas_search = "original:dec-24 or original:dec-25 or original:dec-26";
// What the Christmas favourite searched before: files created on Christmas Day, whenever they were taken.
static constexpr auto christmas_search_before = "created: dec.25";

settings_t setting;

void connect_yuv_latch()
{
	render::yuv_textures_allowed = setting.use_yuv;
	render::on_yuv_fault = []
	{
		setting.use_yuv = false;
		setting.write();
	};
}

static std::atomic<uint64_t> s_feature_use{0};

void record_feature_use(const uint64_t f)
{
	s_feature_use.fetch_or(f, std::memory_order_relaxed);
}

uint64_t features_used_since_last_report()
{
	return s_feature_use.load(std::memory_order_relaxed);
}

void load_feature_use(const uint64_t f)
{
	s_feature_use.store(f, std::memory_order_relaxed);
}

void clear_reported_feature_use(const uint64_t reported)
{
	s_feature_use.fetch_and(~reported, std::memory_order_relaxed);
}

constexpr uint32_t operator|(group_key_type lhs, group_key_type rhs)
{
	return static_cast<uint32_t>(lhs) | static_cast<uint32_t>(rhs);
}

constexpr uint32_t operator|(const uint32_t lhs, group_key_type rhs)
{
	return lhs | static_cast<uint32_t>(rhs);
}

// items that are details by default
constexpr uint32_t default_detail_items = group_key_type::folder | group_key_type::audio |
                                          group_key_type::grouped_no_value | group_key_type::archive |
                                          group_key_type::other | group_key_type::retro;

bool settings_t::is_detail_display(const group_key_type type) const
{
	return (detail_items & static_cast<uint32_t>(type)) != 0;
}

void settings_t::set_detail_display(const group_key_type type, const bool detail)
{
	if (detail)
	{
		detail_items |= static_cast<uint32_t>(type);
	}
	else
	{
		detail_items &= ~static_cast<uint32_t>(type);
	}
}

int settings_t::item_scale_snaps[item_scale_count];

static void init_item_scale_snaps()
{
	auto prime = 5059.0;

	for (auto i = 0; i < settings_t::item_scale_count; i++)
	{
		settings_t::item_scale_snaps[i] = core::round(std::sqrt(prime));
		prime *= 1.3333;
	}
}

static int item_scale_snap_position(const int index)
{
	const auto clamped_index = std::clamp(index, 0, settings_t::item_scale_count - 1);
	const auto min_dimension = settings_t::item_scale_snaps[0];
	const auto dimension_range = settings_t::item_scale_snaps[settings_t::item_scale_count - 1] - min_dimension;
	return core::round(static_cast<double>(settings_t::item_scale_snaps[clamped_index] - min_dimension) *
	                   settings_t::item_scale_position_max / std::max(1, dimension_range));
}

int settings_t::item_scale_slider_position() const
{
	return item_scale_position < 0 ? item_scale_snap_position(item_scale)
	                               : std::clamp(item_scale_position, 0, item_scale_position_max);
}

void settings_t::select_only_description()
{
	set_title = set_comment = set_synopsis = set_rating = set_year = false;
	set_original = set_created = false;
	set_episode = set_season = set_track = set_disk = false;
	set_artist = set_album = set_album_artist = set_genre = set_tv_show = false;
	set_copyright_notice = set_copyright_creator = set_copyright_source = set_copyright_credit = set_copyright_url =
		false;
	set_caption = true;
}

int settings_t::item_scale_dimension() const
{
	const auto min_dimension = item_scale_snaps[0];
	const auto dimension_range = item_scale_snaps[item_scale_count - 1] - min_dimension;
	return min_dimension +
	       core::round(static_cast<double>(item_scale_slider_position()) * dimension_range / item_scale_position_max);
}

void settings_t::set_item_scale_position(const int position)
{
	item_scale_position = std::clamp(position, 0, item_scale_position_max);
	item_scale = 0;
	for (auto index = 1; index < item_scale_count; ++index)
	{
		if (std::abs(item_scale_snap_position(index) - item_scale_position) <
		    std::abs(item_scale_snap_position(item_scale) - item_scale_position))
		{
			item_scale = index;
		}
	}
}

void settings_t::step_item_scale(const int direction, const bool wrap)
{
	if (direction == 0) return;
	const auto current = item_scale_position < 0 ? item_scale_snap_position(item_scale) : item_scale_position;
	if (direction > 0)
	{
		for (auto index = 0; index < item_scale_count; ++index)
		{
			const auto position = item_scale_snap_position(index);
			if (position > current)
			{
				item_scale = index;
				item_scale_position = position;
				return;
			}
		}
		// A wheel or a pinch past the largest size stays there; only the toggle button cycles.
		if (!wrap) return;
		item_scale = 0;
	}
	else
	{
		for (auto index = item_scale_count - 1; index >= 0; --index)
		{
			const auto position = item_scale_snap_position(index);
			if (position < current)
			{
				item_scale = index;
				item_scale_position = position;
				return;
			}
		}
		if (!wrap) return;
		item_scale = item_scale_count - 1;
	}

	item_scale_position = item_scale_snap_position(item_scale);
}

// Slot for each view that shows a controls panel. Order must match s_view_splitter_names so a
// stored position can never be attributed to a different view after a reorder.
static int view_splitter_index(const view_type view)
{
	switch (view)
	{
	case view_type::edit: return 0;
	case view_type::rename: return 1;
	case view_type::batch: return 2;
	case view_type::import: return 3;
	case view_type::sync: return 4;
	case view_type::locate: return 5;
	case view_type::tags: return 6;
	case view_type::faces: return 7;
	default: return -1;
	}
}

static constexpr std::string_view s_view_splitter_names[settings_t::view_splitter_count] = {"edit",  "rename",
                                                                                            "batch", "import",
                                                                                            "sync",  "locate",
                                                                                            "tags",  "faces"};

int settings_t::view_splitter(const view_type view) const
{
	const auto index = view_splitter_index(view);
	return index < 0 ? 0 : view_splitter_positions[index];
}

bool settings_t::set_view_splitter(const view_type view, const int pos)
{
	const auto index = view_splitter_index(view);
	if (index < 0 || view_splitter_positions[index] == pos) return false;
	view_splitter_positions[index] = pos;
	return true;
}

settings_t::settings_t()
{
	init_item_scale_snaps();

	language = "en";
	show_rotated = true;
	show_results = true;
	create_originals = true;
#ifndef DIFFRACTOR_PACKAGE_UPDATES
	check_for_updates = true;
#endif
#ifndef WINSTORE
	send_crash_dumps = true;
#endif
	show_hidden = false;
	show_debug_info = false;
	use_gpu = true;
	use_d3d11va = true;
	use_yuv = true;
	confirm_deletions = true;
	confirm_rotations = true;
	first_run_today = true;
	first_run_ever = true;
	repeat = repeat_mode::repeat_none;
	subtitles = subtitle_mode::foreign;
	subtitle_language.clear();
	read_nfo = false;
	auto_play = true;
	auto_advance = true;
	scale_up = false;
	highlight_large_items = true;
	sort_dates_descending = true;
	sort_names_descending = false;
	sort_sizes_ascending = false;
	show_sidebar = true;
	large_font = false;
	raw_preview = true;
	default_location = gps_coordinate(51.5255317687988, -0.116743430495262); // London
	detail_items = default_detail_items;

	instantiations = 0;

	copyright_notice = std::format("\xC2\xA9 {} {} - All Rights Reserved", core::utc_now().year(),
	                               platform::user_name());
	copyright_creator = platform::user_name();
	artist = platform::user_name();

	thumbnail_max_dimension = {320, 256};
	media_volume = 1000;
	jpeg_save_quality = 90;
	webp_quality = 70;
	webp_lossless = false;
	jxl_quality = 90;
	jxl_lossless = false;
	avif_quality = 75;
	avif_lossless = false;
	slideshow_delay = 3;
	seek_step = 5;
	item_splitter_pos = item_splitter_max / 2;

	write_folder = known_path(platform::known_folder::pictures).text();

	import.source_path = known_path(platform::known_folder::onedrive_camera_roll).text();
	import.destination_path = known_path(platform::known_folder::pictures).text();
	import.dest_folder_structure = default_custom_folder_structure;
	import.is_move = false;
	import.set_created_date = true;
	import.rename_different_attributes = true;

	sync.local_path = known_path(platform::known_folder::pictures).text();
	// A backup in OneDrive where the system has one. Without it no folder is worth guessing - combined with nothing,
	// "backup" is \backup, at the root of whichever drive is current - so Sync waits for one to be chosen.
	const auto onedrive_pictures = known_path(platform::known_folder::onedrive_pictures);
	sync.remote_path.clear();
	if (!onedrive_pictures.is_empty()) sync.remote_path = onedrive_pictures.combine("backup").text();
	sync.sync_collection = true;
	sync.sync_local_remote = true;
	sync.sync_remote_local = false;
	sync.sync_delete_local = false;
	sync.sync_delete_remote = false;

	desktop_background.maximize = true;

	email.zip = false;
	email.convert = true;
	email.limit = true;
	email.max_side = 1024;

	// Nothing changed unless asked; the size is what a ticked limit starts from.
	share.zip = false;
	share.convert = false;
	share.limit = false;
	share.max_side = 1024;

	convert.to_jpeg = true;
	convert.to_png = false;
	convert.to_webp = false;
	convert.to_jxl = false;
	convert.to_avif = false;
	convert.limit_dimension = false;
	convert.max_side = 1024;
	convert.jpeg_quality = 90;
	convert.webp_quality = 70;
	convert.webp_lossless = false;
	convert.jxl_quality = 90;
	convert.jxl_lossless = false;
	convert.avif_quality = 75;
	convert.avif_lossless = false;

	sidebar.show_total_items = true;
	sidebar.show_history = true;
	sidebar.show_world_map = true;
	sidebar.show_drives = true;
	sidebar.show_favorite_searches = true;
	sidebar.show_tags = true;
	sidebar.show_ratings = true;
	sidebar.show_labels = true;
	sidebar.history_start_year = 0;
	explore.calendar = false;

	collection.pictures = true;
	collection.video = true;
	collection.music = false;
	collection.drop_box = false;
	collection.onedrive_pictures = false;
	collection.onedrive_video = false;
	collection.onedrive_music = false;

	favorite_searches = {
		{"Last 7 days", "age: 7"},
		{christmas_title, christmas_search},
		{"Desktop", std::string(known_path(platform::known_folder::desktop).text())},
		{"Downloads", std::string(known_path(platform::known_folder::downloads).text())},
		{"Pictures", std::string(known_path(platform::known_folder::pictures).text())},
		{"Videos", std::string(known_path(platform::known_folder::video).text())},
	};

	rename.name_template = "Item ###";
	rename.start_seq = "1";

	set_copyright_credit = false;
	set_copyright_source = false;
	set_copyright_creator = false;
	set_copyright_notice = false;
	set_copyright_url = false;
	set_artist = false;
	set_caption = false;
	set_album = false;
	set_album_artist = false;
	set_genre = false;
	set_tv_show = false;
	set_title = false;
	set_comment = false;
	set_synopsis = false;
	set_rating = false;
	set_year = false;
	set_original = false;
	set_created = false;
	set_episode = false;
	set_season = false;
	set_track = false;
	set_disk = false;

	available_version = s_app_version;
};

void settings_t::reset_presentation()
{
	// Taken from a fresh instance rather than repeated literals, so this cannot drift away from
	// what a first run actually looks like.
	const settings_t defaults;

	show_sidebar = defaults.show_sidebar;
	show_other_screen = defaults.show_other_screen;
	sidebar = defaults.sidebar;
	large_font = defaults.large_font;
	show_debug_info = defaults.show_debug_info;
	show_shadow = defaults.show_shadow;
	zoom_navigator = defaults.zoom_navigator;
	item_scale = defaults.item_scale;
	item_scale_position = defaults.item_scale_position;
	item_splitter_pos = defaults.item_splitter_pos;
	view_splitter_positions = defaults.view_splitter_positions;
	detail_items = defaults.detail_items;

	// Not the defaults: a crash before the first frame is most often the graphics path, and the
	// user cannot turn it off from a window that never appears. use_yuv is left alone: it is a
	// latch only a driver fault clears and no option sets again, so clearing it here disabled YUV
	// textures for good. Turning the GPU off already keeps them out of this session.
	use_gpu = false;
	use_d3d11va = false;
}

// -profile: set once, while the command line is read and before anything reads settings or opens the index.
static core::folder_path s_profile_folder;

void use_profile_folder(const core::folder_path folder)
{
	s_profile_folder = folder;
	platform::use_settings_folder(folder);
}

core::folder_path app_cache_folder()
{
	if (!s_profile_folder.is_empty()) return s_profile_folder;
	return known_path(platform::known_folder::app_cache_data);
}

core::folder_path app_data_folder()
{
	if (!s_profile_folder.is_empty()) return s_profile_folder;
	return known_path(platform::known_folder::app_data);
}

static bool is_valid_collision_policy(const uint32_t value) noexcept
{
	return value <= static_cast<uint32_t>(collision_policy::auto_rename);
}

// An enumeration is read only where the store holds one of its states, rather than inventing one: an enumerator no
// switch has an arm for behaves as none while the menu ticks nothing.
template <typename E>
static bool read_state(const platform::setting_file& store, const std::string_view section, const std::string_view name,
                       E& value, bool (*const valid)(uint32_t))
{
	const auto stored = store.get<uint32_t>(section, name);
	if (!stored || !valid(*stored)) return false;
	value = static_cast<E>(*stored);
	return true;
}

void settings_t::read()
{
	const auto store = platform::settings();

	store->read({}, s_hidden, show_hidden);
	store->read({}, s_reuse_existing_window, reuse_existing_window);
	_saved_reuse_existing_window = reuse_existing_window;
	store->read({}, s_show_shadow, show_shadow);
	store->read({}, s_last_played_pos, last_played_pos);
	store->read({}, s_show_help_tooltips, show_help_tooltips);
	store->read({}, s_show_performance_timings, show_debug_info);
	store->read({}, s_use_gpu, use_gpu);
	store->read({}, s_use_d3d11_va, use_d3d11va);
	store->read({}, s_use_yuv, use_yuv);
	store->read({}, s_confirm, confirm_deletions);
	store->read({}, s_confirm_rotate, confirm_rotations);
	read_state(*store, {}, s_repeat, repeat, is_valid_repeat_mode);
	if (read_state(*store, {}, s_zoom_navigator, zoom_navigator, is_valid_zoom_navigator_mode) &&
	    zoom_navigator == zoom_navigator_mode::pinned)
	{
		zoom_navigator = zoom_navigator_mode::auto_hide;
	}
	read_state(*store, {}, s_subtitles, subtitles, is_valid_subtitle_mode);
	store->read({}, s_subtitle_language, subtitle_language);
	store->read({}, s_read_nfo, read_nfo);
	store->read({}, s_auto_play, auto_play);
	store->read({}, s_auto_advance, auto_advance);
	store->read({}, s_scale_up, scale_up);
	store->read({}, s_highlight_large_items, highlight_large_items);
	store->read({}, s_sort_dates_descending, sort_dates_descending);
	store->read({}, s_stop_at_ends, stop_at_ends);
	store->read({}, s_on_this_day_folders, on_this_day_folders);
	store->read({}, s_on_this_day_people, on_this_day_people);
	// The searches On this day makes read what it leaves out from here, on any thread.
	df::set_on_this_day_exclusions(on_this_day_exclusions_of(*this));
	store->read({}, s_sort_names_descending, sort_names_descending);
	store->read({}, s_sort_sizes_ascending, sort_sizes_ascending);
	store->read({}, g_show_navigation_bar, show_sidebar);
	store->read({}, s_show_other_screen, show_other_screen);
	store->read({}, s_other_screen, other_screen);
	store->read({}, s_other_screen_name, other_screen_name);
	store->read({}, s_other_screen_captions, other_screen_captions);
	store->read({}, g_detail_items, detail_items);
	store->read({}, s_volume, media_volume);
	store->read({}, s_quality, jpeg_save_quality);
	store->read({}, s_webp_quality, webp_quality);
	store->read({}, s_webp_lossless, webp_lossless);
	store->read({}, s_jxl_quality, jxl_quality);
	store->read({}, s_jxl_lossless, jxl_lossless);
	store->read({}, s_avif_quality, avif_quality);
	store->read({}, s_avif_lossless, avif_lossless);
	store->read({}, s_slideshow_delay, slideshow_delay);
	slideshow_delay = std::clamp(slideshow_delay, min_slideshow_delay, max_slideshow_delay);
	store->read({}, s_seek_step, seek_step);
	seek_step = std::clamp(seek_step, min_seek_step, max_seek_step);
	store->read({}, s_items_scale, item_scale);
	store->read({}, s_items_scale_position, item_scale_position);
	if (item_scale_position < 0) item_scale_position = item_scale_snap_position(item_scale);
	set_item_scale_position(item_scale_position);
	store->read({}, s_item_splitter, item_splitter_pos);

	for (auto i = 0; i < view_splitter_count; ++i)
	{
		store->read(s_view_splitters, s_view_splitter_names[i], view_splitter_positions[i]);
	}

	store->read({}, s_update_min, min_show_update_day);
	store->read({}, s_large_font, large_font);
	store->read({}, s_verbose_metadata, verbose_metadata);
	store->read({}, s_raw_preview, raw_preview);
	store->read({}, s_lang, language);
	store->read({}, s_sound_device, sound_device);
	store->read({}, s_out_folder, write_folder);
	store->read({}, s_show_rotated, show_rotated);
	store->read({}, s_show_results, show_results);
	store->read({}, s_create_originals, create_originals);
	store->read({}, s_media_index_first, media_index_first);
	store->read({}, s_media_repair, media_repair);
#ifndef DIFFRACTOR_PACKAGE_UPDATES
	store->read({}, s_check_for_updates, check_for_updates);
#endif
#ifndef WINSTORE
	store->read({}, s_send_crash_dumps, send_crash_dumps);
#endif

	auto lat = default_location.latitude();
	auto lng = default_location.longitude();
	store->read({}, s_location_latitude, lat);
	store->read({}, s_location_longitude, lng);
	default_location.latitude(lat);
	default_location.longitude(lng);

	store->read({}, s_locate_only_without_location, locate_only_without_location);

	store->read({}, s_available_version, available_version);
	store->read({}, s_available_test_version, available_test_version);
	store->read({}, s_favorite_tags_old, favorite_tags);
	store->read({}, s_favorite_tags, favorite_tags);
	store->read({}, s_favorite_tags_initialized, favorite_tags_initialized);

	store->read({}, s_copyright, copyright_notice);
	store->read({}, s_creator, copyright_creator);
	store->read({}, s_source, copyright_source);
	store->read({}, s_credit, copyright_credit);
	store->read({}, s_url, copyright_url);
	store->read({}, s_artist, artist);
	store->read({}, s_caption, caption);
	store->read({}, s_album, album);
	store->read({}, s_album_artist, album_artist);
	store->read({}, s_genre, genre);
	store->read({}, s_tv_show, tv_show);

	store->read({}, s_set_copyright, set_copyright_credit);
	store->read({}, s_set_creator, set_copyright_creator);
	store->read({}, s_set_source, set_copyright_source);
	store->read({}, s_set_credit, set_copyright_notice);
	store->read({}, s_set_url, set_copyright_url);
	store->read({}, s_set_artist, set_artist);
	store->read({}, s_set_caption, set_caption);
	store->read({}, s_set_album, set_album);
	store->read({}, s_set_album_artist, set_album_artist);
	store->read({}, s_set_genre, set_genre);
	store->read({}, s_set_tv_show, set_tv_show);
	store->read({}, s_set_title, set_title);
	store->read({}, s_set_comment, set_comment);
	store->read({}, s_set_synopsis, set_synopsis);
	store->read({}, s_set_rating, set_rating);
	store->read({}, s_set_year, set_year);
	store->read({}, s_set_created, set_original);
	store->read({}, s_set_date_created, set_created);
	store->read({}, s_set_episode, set_episode);
	store->read({}, s_set_season, set_season);
	store->read({}, s_set_track, set_track);
	store->read({}, s_set_disk, set_disk);

	uint64_t stored_feature_use = 0;
	store->read({}, s_features, stored_feature_use);
	load_feature_use(stored_feature_use);
	store->read({}, s_instantiations, instantiations);

	int last_run = 0;
	store->read({}, s_last_run, last_run);
	first_run_today = last_run != static_cast<int>(core::utc_now().to_days());
	store->read({}, s_first_time, first_run_ever);
	// A profile that ran before this flag was kept is taken to have read its collection then.
	collection_read = last_run != 0;
	store->read({}, s_collection_read, collection_read);

	store->read(s_rename, s_template, rename.name_template);
	store->read(s_rename, s_start, rename.start_seq);
	read_state(*store, s_rename, s_collision, rename.collision, is_valid_collision_policy);

	store->read(s_import, s_source_path, import.source_path);
	store->read(s_import, s_source_filter, import.source_filter);
	store->read(s_import, s_dest_path, import.destination_path);
	store->read(s_import, s_move, import.is_move);
	store->read(s_import, s_set_created_date, import.set_created_date);
	store->read(s_import, s_ignore_previous, import.ignore_previous);
	store->read(s_import, s_custom_folder_structure, import.dest_folder_structure);
	store->read(s_import, s_rename_different_attributes, import.rename_different_attributes);
	read_state(*store, s_import, s_collision, import.collision, is_valid_collision_policy);

	store->read(s_sync, s_local_path, sync.local_path);
	store->read(s_sync, s_remote_path, sync.remote_path);
	store->read(s_sync, s_sync_collection, sync.sync_collection);
	store->read(s_sync, s_sync_local_remote, sync.sync_local_remote);
	store->read(s_sync, s_sync_remote_local, sync.sync_remote_local);
	store->read(s_sync, s_sync_delete_local, sync.sync_delete_local);
	store->read(s_sync, s_sync_delete_remote, sync.sync_delete_remote);
	read_state(*store, s_sync, s_collision, sync.collision, is_valid_collision_policy);

	store->read(s_wall_paper, s_maximize, desktop_background.maximize);

	store->read(s_convert, s_jpg, convert.to_jpeg);
	store->read(s_convert, s_png, convert.to_png);
	store->read(s_convert, s_webp, convert.to_webp);
	store->read(s_convert, s_jxl, convert.to_jxl);
	store->read(s_convert, s_avif, convert.to_avif);
	store->read(s_convert, s_limit_dimension, convert.limit_dimension);
	store->read(s_convert, s_max, convert.max_side);
	store->read(s_convert, s_quality, convert.jpeg_quality);
	store->read(s_convert, s_webp_quality, convert.webp_quality);
	store->read(s_convert, s_webp_lossless, convert.webp_lossless);
	store->read(s_convert, s_jxl_quality, convert.jxl_quality);
	store->read(s_convert, s_jxl_lossless, convert.jxl_lossless);
	store->read(s_convert, s_avif_quality, convert.avif_quality);
	store->read(s_convert, s_avif_lossless, convert.avif_lossless);
	read_state(*store, s_convert, s_collision, convert.collision, is_valid_collision_policy);

	store->read(s_email, s_to, email.to);
	store->read(s_email, s_subject, email.subject);
	store->read(s_email, s_message, email.message);
	store->read(s_email, s_zip, email.zip);
	store->read(s_email, s_convert, email.convert);
	store->read(s_email, s_limit, email.limit);
	store->read(s_email, s_max, email.max_side);

	store->read(s_share, s_zip, share.zip);
	store->read(s_share, s_convert, share.convert);
	store->read(s_share, s_limit, share.limit);
	store->read(s_share, s_max, share.max_side);

	store->read(s_index, s_pictures, collection.pictures);
	store->read(s_index, s_video, collection.video);
	store->read(s_index, s_music, collection.music);
	store->read(s_index, s_drop_box, collection.drop_box);
	store->read(s_index, s_onedrive_pictures, collection.onedrive_pictures);
	store->read(s_index, s_onedrive_video, collection.onedrive_video);
	store->read(s_index, s_onedrive_music, collection.onedrive_music);
	store->read(s_index, s_more, collection.more_folders);
	store->read(s_index, s_library_types, collection.library_types);
	store->read(s_index, s_without_subfolders, collection.without_subfolders);
	// A setting from before videos were read for faces turns face search on for both.
	auto faces_enabled = false;
	store->read(s_faces, s_faces_enabled, faces_enabled);
	faces.photos = faces.videos = faces_enabled;
	store->read(s_faces, s_faces_photos, faces.photos);
	store->read(s_faces, s_faces_videos, faces.videos);
	store->read(s_faces, s_faces_paused, faces.paused);
	store->read(s_faces, s_faces_groups_width, faces.groups_width);
	store->read(s_faces, s_faces_tile_size, faces.tile_size);
	faces.tile_size = std::clamp(faces.tile_size, faces_t::min_tile_size, faces_t::max_tile_size);
	store->read(s_faces, s_faces_next_after_naming, faces.next_after_naming);

	auto favorites_version = 0;
	store->read(s_favorite_searches, s_version, favorites_version);

	if (favorites_version >= favorite_searches_version)
	{
		auto count = 0;
		store->read(s_favorite_searches, s_count, count);
		count = std::clamp(count, 0, max_favorite_searches);
		favorite_searches.clear();

		for (auto i = 0; i < count; ++i)
		{
			auto& favorite = favorite_searches.emplace_back();
			store->read(s_favorite_searches, std::format("{}{}", s_title, i), favorite.title);
			store->read(s_favorite_searches, std::format("{}{}", s_path, i), favorite.path);
			store->read(s_favorite_searches, std::format("{}{}", s_heading, i), favorite.heading);
		}
	}
	else
	{
		// Each slot read over the default in its place, as the slots always were; a store with none keeps the list.
		std::vector<favorite_search> slots(favorite_search_slot_count);
		std::copy_n(favorite_searches.begin(), std::min(favorite_searches.size(), slots.size()), slots.begin());
		auto stored = false;

		for (auto i = 0; i < favorite_search_slot_count; ++i)
		{
			stored |= store->read(s_favorite_search, std::format("{}{}", s_title, i), slots[i].title);
			stored |= store->read(s_favorite_search, std::format("{}{}", s_path, i), slots[i].path);
		}

		if (stored) favorite_searches = favorites_from_slots(slots);
	}

	store->read(s_sidebar, s_show_total_items, sidebar.show_total_items);
	store->read(s_sidebar, s_show_history, sidebar.show_history);
	store->read(s_sidebar, s_show_world_map, sidebar.show_world_map);
	store->read(s_sidebar, s_show_drives, sidebar.show_drives);
	store->read(s_sidebar, s_show_favorite_searches, sidebar.show_favorite_searches);
	store->read(s_sidebar, s_show_tags, sidebar.show_tags);
	store->read(s_sidebar, s_show_ratings, sidebar.show_ratings);
	store->read(s_sidebar, s_show_labels, sidebar.show_labels);
	store->read(s_sidebar, s_favorite_tags, sidebar.show_favorite_tags_only);
	if (!store->read(s_sidebar, s_history_start_year, sidebar.history_start_year))
	{
		int history_years = 0;
		if (store->read(s_sidebar, s_history_years, history_years) && history_years > 0)
		{
			sidebar.history_start_year = core::utc_now().date().year - history_years + 1;
		}
	}
	store->read(s_sidebar, s_sidebar_width, sidebar.width);
	store->read(s_explore, s_explore_calendar, explore.calendar);
}

void settings_t::write() const
{
	const auto store = platform::settings();

	store->write({}, s_hidden, show_hidden);
	if (!_saved_reuse_existing_window || *_saved_reuse_existing_window != reuse_existing_window)
	{
		if (store->write({}, s_reuse_existing_window, reuse_existing_window))
			_saved_reuse_existing_window = reuse_existing_window;
		else core::log(__FUNCTION__, "Could not save the window reuse preference");
	}
	store->write({}, s_show_shadow, show_shadow);
	store->write({}, s_last_played_pos, last_played_pos);
	store->write({}, s_show_help_tooltips, show_help_tooltips);
	store->write({}, s_show_performance_timings, show_debug_info);
	store->write({}, s_use_gpu, use_gpu);
	store->write({}, s_use_d3d11_va, use_d3d11va);
	store->write({}, s_use_yuv, use_yuv);
	store->write({}, s_confirm, confirm_deletions);
	store->write({}, s_confirm_rotate, confirm_rotations);
	store->write({}, s_repeat, repeat);
	store->write({}, s_zoom_navigator, zoom_navigator);
	store->write({}, s_subtitles, subtitles);
	store->write({}, s_subtitle_language, subtitle_language);
	store->write({}, s_read_nfo, read_nfo);
	store->write({}, s_auto_play, auto_play);
	store->write({}, s_auto_advance, auto_advance);
	store->write({}, s_scale_up, scale_up);
	store->write({}, s_highlight_large_items, highlight_large_items);
	store->write({}, s_sort_dates_descending, sort_dates_descending);
	store->write({}, s_stop_at_ends, stop_at_ends);
	store->write({}, s_on_this_day_folders, on_this_day_folders);
	store->write({}, s_on_this_day_people, on_this_day_people);
	store->write({}, s_sort_names_descending, sort_names_descending);
	store->write({}, s_sort_sizes_ascending, sort_sizes_ascending);
	store->write({}, g_show_navigation_bar, show_sidebar);
	store->write({}, s_show_other_screen, show_other_screen);
	store->write({}, s_other_screen, other_screen);
	store->write({}, s_other_screen_name, other_screen_name);
	store->write({}, s_other_screen_captions, other_screen_captions);
	store->write({}, g_detail_items, detail_items);
	store->write({}, s_volume, media_volume);
	store->write({}, s_quality, jpeg_save_quality);
	store->write({}, s_webp_quality, webp_quality);
	store->write({}, s_webp_lossless, webp_lossless);
	store->write({}, s_jxl_quality, jxl_quality);
	store->write({}, s_jxl_lossless, jxl_lossless);
	store->write({}, s_avif_quality, avif_quality);
	store->write({}, s_avif_lossless, avif_lossless);
	store->write({}, s_slideshow_delay, slideshow_delay);
	store->write({}, s_seek_step, seek_step);
	store->write({}, s_items_scale, item_scale);
	store->write({}, s_items_scale_position, item_scale_position);
	store->write({}, s_item_splitter, item_splitter_pos);

	for (auto i = 0; i < view_splitter_count; ++i)
	{
		store->write(s_view_splitters, s_view_splitter_names[i], view_splitter_positions[i]);
	}

	store->write({}, s_update_min, min_show_update_day);
	store->write({}, s_large_font, large_font);
	store->write({}, s_verbose_metadata, verbose_metadata);
	store->write({}, s_raw_preview, raw_preview);
	store->write({}, s_lang, language);
	store->write({}, s_sound_device, sound_device);
	store->write({}, s_out_folder, write_folder);
	store->write({}, s_show_rotated, show_rotated);
	store->write({}, s_show_results, show_results);
	store->write({}, s_create_originals, create_originals);
	store->write({}, s_media_index_first, media_index_first);
	store->write({}, s_media_repair, media_repair);
#ifndef DIFFRACTOR_PACKAGE_UPDATES
	store->write({}, s_check_for_updates, check_for_updates);
#endif
#ifndef WINSTORE
	store->write({}, s_send_crash_dumps, send_crash_dumps);
#endif
	store->write({}, s_last_run, core::utc_now().to_days());
	store->write({}, s_location_latitude, default_location.latitude());
	store->write({}, s_location_longitude, default_location.longitude());
	store->write({}, s_locate_only_without_location, locate_only_without_location);
	store->write({}, s_available_version, available_version);
	store->write({}, s_available_test_version, available_test_version);
	store->write({}, s_favorite_tags, favorite_tags);
	store->write({}, s_favorite_tags_initialized, favorite_tags_initialized);
	store->write({}, s_first_time, first_run_ever);
	store->write({}, s_collection_read, collection_read);
	store->write({}, s_copyright, copyright_notice);
	store->write({}, s_creator, copyright_creator);
	store->write({}, s_source, copyright_source);
	store->write({}, s_credit, copyright_credit);
	store->write({}, s_url, copyright_url);
	store->write({}, s_artist, artist);
	store->write({}, s_caption, caption);
	store->write({}, s_album, album);
	store->write({}, s_album_artist, album_artist);
	store->write({}, s_genre, genre);
	store->write({}, s_tv_show, tv_show);

	store->write({}, s_set_copyright, set_copyright_credit);
	store->write({}, s_set_creator, set_copyright_creator);
	store->write({}, s_set_source, set_copyright_source);
	store->write({}, s_set_credit, set_copyright_notice);
	store->write({}, s_set_url, set_copyright_url);
	store->write({}, s_set_artist, set_artist);
	store->write({}, s_set_caption, set_caption);
	store->write({}, s_set_album, set_album);
	store->write({}, s_set_album_artist, set_album_artist);
	store->write({}, s_set_genre, set_genre);
	store->write({}, s_set_tv_show, set_tv_show);
	store->write({}, s_set_title, set_title);
	store->write({}, s_set_comment, set_comment);
	store->write({}, s_set_synopsis, set_synopsis);
	store->write({}, s_set_rating, set_rating);
	store->write({}, s_set_year, set_year);
	store->write({}, s_set_created, set_original);
	store->write({}, s_set_date_created, set_created);
	store->write({}, s_set_episode, set_episode);
	store->write({}, s_set_season, set_season);
	store->write({}, s_set_track, set_track);
	store->write({}, s_set_disk, set_disk);

	store->write({}, s_features, features_used_since_last_report());
	store->write({}, s_instantiations, instantiations);

	store->write(s_rename, s_template, rename.name_template);
	store->write(s_rename, s_start, rename.start_seq);
	store->write(s_rename, s_collision, rename.collision);

	store->write(s_import, s_source_path, import.source_path);
	store->write(s_import, s_source_filter, import.source_filter);
	store->write(s_import, s_dest_path, import.destination_path);
	store->write(s_import, s_move, import.is_move);
	store->write(s_import, s_set_created_date, import.set_created_date);
	store->write(s_import, s_ignore_previous, import.ignore_previous);
	store->write(s_import, s_custom_folder_structure, import.dest_folder_structure);
	store->write(s_import, s_rename_different_attributes, import.rename_different_attributes);
	store->write(s_import, s_collision, import.collision);

	store->write(s_sync, s_local_path, sync.local_path);
	store->write(s_sync, s_remote_path, sync.remote_path);
	store->write(s_sync, s_sync_collection, sync.sync_collection);
	store->write(s_sync, s_sync_local_remote, sync.sync_local_remote);
	store->write(s_sync, s_sync_remote_local, sync.sync_remote_local);
	store->write(s_sync, s_sync_delete_local, sync.sync_delete_local);
	store->write(s_sync, s_sync_delete_remote, sync.sync_delete_remote);
	store->write(s_sync, s_collision, sync.collision);

	store->write(s_wall_paper, s_maximize, desktop_background.maximize);

	store->write(s_convert, s_jpg, convert.to_jpeg);
	store->write(s_convert, s_png, convert.to_png);
	store->write(s_convert, s_webp, convert.to_webp);
	store->write(s_convert, s_jxl, convert.to_jxl);
	store->write(s_convert, s_avif, convert.to_avif);
	store->write(s_convert, s_limit_dimension, convert.limit_dimension);
	store->write(s_convert, s_max, convert.max_side);
	store->write(s_convert, s_quality, convert.jpeg_quality);
	store->write(s_convert, s_webp_quality, convert.webp_quality);
	store->write(s_convert, s_webp_lossless, convert.webp_lossless);
	store->write(s_convert, s_jxl_quality, convert.jxl_quality);
	store->write(s_convert, s_jxl_lossless, convert.jxl_lossless);
	store->write(s_convert, s_avif_quality, convert.avif_quality);
	store->write(s_convert, s_avif_lossless, convert.avif_lossless);
	store->write(s_convert, s_collision, convert.collision);

	store->write(s_email, s_to, email.to);
	store->write(s_email, s_subject, email.subject);
	store->write(s_email, s_message, email.message);
	store->write(s_email, s_zip, email.zip);
	store->write(s_email, s_convert, email.convert);
	store->write(s_email, s_limit, email.limit);
	store->write(s_email, s_max, email.max_side);

	store->write(s_share, s_zip, share.zip);
	store->write(s_share, s_convert, share.convert);
	store->write(s_share, s_limit, share.limit);
	store->write(s_share, s_max, share.max_side);

	store->write(s_index, s_pictures, collection.pictures);
	store->write(s_index, s_video, collection.video);
	store->write(s_index, s_music, collection.music);
	store->write(s_index, s_drop_box, collection.drop_box);
	store->write(s_index, s_onedrive_pictures, collection.onedrive_pictures);
	store->write(s_index, s_onedrive_video, collection.onedrive_video);
	store->write(s_index, s_onedrive_music, collection.onedrive_music);
	store->write(s_index, s_more, collection.more_folders);
	store->write(s_index, s_library_types, collection.library_types);
	store->write(s_index, s_without_subfolders, collection.without_subfolders);
	// Kept for a build from before videos were read, which knows face search on or off alone.
	store->write(s_faces, s_faces_enabled, faces.is_on());
	store->write(s_faces, s_faces_photos, faces.photos);
	store->write(s_faces, s_faces_videos, faces.videos);
	store->write(s_faces, s_faces_paused, faces.paused);
	store->write(s_faces, s_faces_groups_width, faces.groups_width);
	store->write(s_faces, s_faces_tile_size, faces.tile_size);
	store->write(s_faces, s_faces_next_after_naming, faces.next_after_naming);

	const auto favorite_count = static_cast<int>(std::min(favorite_searches.size(),
	                                                      static_cast<size_t>(max_favorite_searches)));
	store->write(s_favorite_searches, s_version, favorite_searches_version);
	store->write(s_favorite_searches, s_count, favorite_count);

	for (auto i = 0; i < favorite_count; ++i)
	{
		const auto& favorite = favorite_searches[i];
		store->write(s_favorite_searches, std::format("{}{}", s_title, i), favorite.title);
		store->write(s_favorite_searches, std::format("{}{}", s_path, i), favorite.path);
		store->write(s_favorite_searches, std::format("{}{}", s_heading, i), favorite.heading);
	}

	// Kept for a build from before the list, which shows the first ten favourites and knows no headings.
	auto slot = 0;

	for (const auto& favorite : favorite_searches)
	{
		if (slot == favorite_search_slot_count) break;
		if (favorite.heading) continue;
		store->write(s_favorite_search, std::format("{}{}", s_title, slot), favorite.title);
		store->write(s_favorite_search, std::format("{}{}", s_path, slot), favorite.path);
		++slot;
	}

	for (; slot < favorite_search_slot_count; ++slot)
	{
		store->write(s_favorite_search, std::format("{}{}", s_title, slot), std::string_view{});
		store->write(s_favorite_search, std::format("{}{}", s_path, slot), std::string_view{});
	}

	store->write(s_sidebar, s_show_total_items, sidebar.show_total_items);
	store->write(s_sidebar, s_show_history, sidebar.show_history);
	store->write(s_sidebar, s_show_world_map, sidebar.show_world_map);
	store->write(s_sidebar, s_show_drives, sidebar.show_drives);
	store->write(s_sidebar, s_show_favorite_searches, sidebar.show_favorite_searches);
	store->write(s_sidebar, s_show_tags, sidebar.show_tags);
	store->write(s_sidebar, s_show_ratings, sidebar.show_ratings);
	store->write(s_sidebar, s_show_labels, sidebar.show_labels);
	store->write(s_sidebar, s_favorite_tags, sidebar.show_favorite_tags_only);
	store->write(s_sidebar, s_history_start_year, sidebar.history_start_year);
	store->write(s_sidebar, s_sidebar_width, sidebar.width);
	store->write(s_explore, s_explore_calendar, explore.calendar);
}

std::vector<std::string_view> split_collection_folders(const std::string_view text)
{
	return core::split(text, true, [](const char c) { return c == '\n' || c == '\r'; });
}

df::on_this_day_exclusions on_this_day_exclusions_of(const settings_t& s)
{
	df::on_this_day_exclusions result;

	const auto add_lines = [](const std::string_view text, std::vector<std::string>& lines)
	{
		for (const auto line : split_collection_folders(text))
		{
			const auto entry = core::trim(line);
			if (!entry.empty()) lines.emplace_back(entry);
		}
	};

	add_lines(s.on_this_day_folders, result.folders);
	add_lines(s.on_this_day_people, result.people);
	return result;
}

// Read with quotes stripped, so a line written quoted - as the collection's other folders are - reads back the same.
core::unique_folders parse_folders_without_subfolders(const std::string_view text)
{
	core::unique_folders result;

	for (const auto line : split_collection_folders(text))
	{
		const auto folder = core::trim(line);
		if (!folder.empty()) result.emplace(core::folder_path(folder));
	}

	return result;
}

// Each folder on its own line as it is, as format_library_types writes them: a line is the only separator, so
// nothing is quoted.
std::string format_folders_without_subfolders(const std::vector<core::folder_path>& folders)
{
	std::string result;

	for (const auto& folder : folders)
	{
		if (folder.is_empty()) continue;
		if (!result.empty()) result += '\n';
		result += folder.text().sv();
	}

	return result;
}

std::string_view library_kind_key(const prop::library_kind kind)
{
	switch (kind)
	{
	case prop::library_kind::personal: return "personal";
	case prop::library_kind::films_tv: return "films_tv";
	case prop::library_kind::music: return "music";
	case prop::library_kind::automatic: break;
	}

	return "automatic";
}

std::vector<std::pair<core::folder_path, prop::library_kind>> parse_library_types(const std::string_view text)
{
	std::vector<std::pair<core::folder_path, prop::library_kind>> result;

	for (const auto line : core::split(text, false, [](const char c) { return c == '\n' || c == '\r'; }))
	{
		const auto tab = line.find('\t');
		if (tab == std::string_view::npos) continue;

		const auto key = core::trim(line.substr(0, tab));
		const auto folder = core::trim(line.substr(tab + 1));
		if (folder.empty()) continue;

		constexpr prop::library_kind kinds[] = {prop::library_kind::personal, prop::library_kind::films_tv,
		                                        prop::library_kind::music};

		for (const auto kind : kinds)
		{
			if (core::icmp(key, library_kind_key(kind)) == 0)
			{
				result.emplace_back(core::folder_path(folder), kind);
				break;
			}
		}
	}

	return result;
}

std::string format_library_types(const std::vector<std::pair<core::folder_path, prop::library_kind>>& kinds)
{
	std::string result;

	for (const auto& [folder, kind] : kinds)
	{
		if (kind == prop::library_kind::automatic || folder.is_empty()) continue;
		if (!result.empty()) result += '\n';
		result += library_kind_key(kind);
		result += '\t';
		result += folder.text().sv();
	}

	return result;
}

std::vector<favorite_search> favorites_from_slots(const std::vector<favorite_search>& slots)
{
	std::vector<favorite_search> result;

	for (const auto& slot : slots)
	{
		if (slot.title.empty() && slot.path.empty()) continue;

		auto favorite = favorite_search{slot.title, slot.path};

		// The built-in default no one has changed: the photographs taken over Christmas, rather than the files made on
		// Christmas Day.
		if (favorite.title == christmas_title && favorite.path == christmas_search_before)
			favorite.path = christmas_search;

		result.emplace_back(std::move(favorite));
	}

	return result;
}

std::string format_favorite_searches(const std::vector<favorite_search>& favorites)
{
	std::string result;

	for (const auto& favorite : favorites)
	{
		if (!result.empty()) result += '\n';

		if (favorite.heading)
		{
			result += '#';
			if (!favorite.title.empty()) result += ' ';
			result += favorite.title;
		}
		else
		{
			result += '[';
			result += favorite.title;
			result += "](";
			result += favorite.path;
			result += ')';
		}
	}

	return result;
}

std::vector<favorite_search> parse_favorite_searches(const std::string_view text)
{
	std::vector<favorite_search> result;
	size_t start = 0;

	while (start <= text.size())
	{
		const auto end = std::min(text.find_first_of("\r\n", start), text.size());
		const auto line = core::trim(text.substr(start, end - start));
		start = end + 1;

		if (line.empty()) continue;

		// A heading's # is followed by a space or by nothing, as markdown's is: #holiday is a tag's search.
		if (line.front() == '#')
		{
			const auto words = line.find_first_not_of('#');
			const auto rest = words == std::string_view::npos ? std::string_view{} : line.substr(words);

			if (rest.empty() || core::is_white_space(rest.front()))
			{
				result.push_back({std::string(core::trim(rest)), {}, true});
				continue;
			}
		}

		// The last ]( ends the title, so a title holding brackets of its own reads back as it was written.
		if (line.front() == '[')
		{
			if (const auto split = line.rfind("]("); split != std::string_view::npos)
			{
				auto path = line.substr(split + 2);
				if (!path.empty() && path.back() == ')') path.remove_suffix(1);
				result.push_back({std::string(line.substr(1, split - 1)), std::string(path)});
				continue;
			}
		}

		result.push_back({std::string(line), std::string(line)});
	}

	return result;
}
