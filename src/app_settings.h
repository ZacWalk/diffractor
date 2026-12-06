// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Application settings and configuration. Defines all persistent user preferences
// including display options, collection folders, and import/sync settings.

#pragma once

#include <optional>

#include "model_location.h"
#include "util_interfaces.h"

enum class group_key_type : uint32_t;

namespace prop
{
	enum class library_kind : uint8_t;
}

namespace df
{
	struct on_this_day_exclusions;
}

constexpr auto default_custom_folder_structure = "{year}\\{created}";

// Volume boost above 100%. The device volume caps at 100%, so the 100%..200%
// setting range maps onto a 1x..media_volume_boost_gain software gain - large
// enough to lift very quiet sources well above unity.
constexpr int media_volume_boost = 2000;
constexpr double media_volume_boost_gain = 8.0;

enum class zoom_navigator_mode : uint32_t
{
	auto_hide,
	pinned,
	off
};

constexpr bool is_valid_zoom_navigator_mode(const uint32_t value) noexcept
{
	return value <= static_cast<uint32_t>(zoom_navigator_mode::off);
}

// When subtitles show by themselves.
enum class subtitle_mode : uint32_t
{
	off,
	always,
	// When the speech is not in the viewer's language, as most players offer.
	foreign,
};

constexpr bool is_valid_subtitle_mode(const uint32_t value) noexcept
{
	return value <= static_cast<uint32_t>(subtitle_mode::foreign);
}

// Issue #227: the default sidebar (favorite) tags must be seeded only on the very first
// run, never again. `favorite_tags` is persisted as a single string, so an empty saved
// value is otherwise indistinguishable from "never configured" and the defaults get
// re-injected on every launch, resurrecting tags the user deliberately removed. The
// persisted `favorite_tags_initialized` flag records that the user has configured
// favorites at least once; after that an empty list is respected. Existing installations
// created before the flag was added are also treated as initialized, including when their
// saved list is empty. Returns true only for a newly-created settings root with no favorites.
constexpr bool should_seed_default_favorite_tags(const bool initialized, const bool current_is_empty,
                                                 const bool settings_root_created)
{
	return !initialized && current_is_empty && settings_root_created;
}

// A favourite search the sidebar lists, or a heading between groups of them. A heading names the favourites after
// it and is not a search: it has no path and opens nothing.
struct favorite_search
{
	std::string title;
	std::string path;
	bool heading = false;

	bool operator==(const favorite_search&) const = default;
};

// The ten slots a profile kept its favourites in before they were a list, as the list: in order, with an empty slot
// left out and one without a title kept as it is. The built-in Christmas favourite is corrected while it is exactly
// the old default; one the user edited is left alone.
std::vector<favorite_search> favorites_from_slots(const std::vector<favorite_search>& slots);

// The favourites as Options edits them, one a line: [Title](search or folder), or # and a heading. A line that is
// neither is a favourite named after the search it holds.
std::string format_favorite_searches(const std::vector<favorite_search>& favorites);
std::vector<favorite_search> parse_favorite_searches(std::string_view text);

// A start is "settled" once the window is up and the message loop has gone idle at least once.
// Anything that crashes before that repeats on every relaunch with no user action to blame it on,
// and the user has nothing to click to escape it. After this many consecutive starts that never
// settled, the next one reverts presentation to defaults and turns the graphics path off. Two,
// because one unsettled start is also what an ordinary kill or power loss during launch looks like.
constexpr uint32_t max_unsettled_starts = 2;

constexpr bool should_start_safe(const uint32_t unsettled_starts)
{
	return unsettled_starts >= max_unsettled_starts;
}

struct startup_history
{
	bool safe_start = false;
	bool record = false;
	uint32_t next_unsettled = 0;
};

// The count is shared by every Diffractor process, and launches routinely overlap - Explorer starts
// one process per selected file. Only the process holding the startup scope counts its attempt, so
// several at once cannot add up to a crash history that never happened.
constexpr startup_history decide_startup(const bool owns_startup_scope, const uint32_t unsettled_starts)
{
	if (!owns_startup_scope) return {false, false, unsettled_starts};
	return {should_start_safe(unsettled_starts), true, unsettled_starts + 1};
}

class settings_t
{
	// A stale window closing must not undo a newer routing preference saved by another window.
	mutable std::optional<bool> _saved_reuse_existing_window;

public:
	settings_t();

	void read();
	void write() const;

	// Restores every setting that decides what the window puts on screen, and forces the graphics
	// path off. Used only by a safe start, so it must not touch anything the user cannot re-reach
	// from the UI afterwards: collection roots, recent lists, copyright and task fields all stay.
	void reset_presentation();

	// Constants
	static constexpr int item_splitter_max = 10000;
	static constexpr int item_scale_count = 8;
	static constexpr int item_scale_position_max = 100;
	static int item_scale_snaps[item_scale_count];
	int item_scale_dimension() const;
	// Where the size slider stands: the stored position, or the snap the stored size names when the
	// slider has never been moved.
	int item_scale_slider_position() const;
	void set_item_scale_position(int position);
	// Steps to the next snap in the direction given. Past the last one it stays put, unless wrap asks
	// for the cycle the toggle button makes.
	void step_item_scale(int direction, bool wrap = false);

	// Width of a tool view's controls panel, as a share of the resizable width in
	// view_splitter_max units. Each view keeps its own position; zero means never dragged, so
	// the view still gets its default proportion.
	static constexpr int view_splitter_max = 10000;
	static constexpr int view_splitter_count = 8;
	std::array<int, view_splitter_count> view_splitter_positions{};
	int view_splitter(view_type view) const;
	bool set_view_splitter(view_type view, int pos);

	// Height of a bottom filmstrip/selector, as a share of the frame height in view_splitter_max
	// units; zero keeps each view's default height until the user drags its splitter.
	int strip_splitter_pos = 0;

	// A zero delay would advance the slideshow every tick and divide by zero when drawing progress.
	static constexpr int min_slideshow_delay = 1;
	static constexpr int max_slideshow_delay = 30;
	// How far , and . and the wheel over the scrubber jump through what plays, in seconds.
	static constexpr int min_seek_step = 1;
	static constexpr int max_seek_step = 60;

	sizei thumbnail_max_dimension;
	int media_volume = 0;
	int slideshow_delay = 0;
	int seek_step = 0;
	int item_scale = 5;
	int item_scale_position = -1;
	int item_splitter_pos = 5;
	int min_show_update_day = 0;

	int jpeg_save_quality = 0;
	int webp_quality = 0;
	bool webp_lossless = false;
	int jxl_quality = 0;
	bool jxl_lossless = false;
	int avif_quality = 0;
	bool avif_lossless = false;

	std::string write_folder;
	std::string available_version;
	std::string available_test_version;
	std::string favorite_tags;
	bool favorite_tags_initialized = false;
	std::string language;
	std::string sound_device;
	std::string copyright_credit;
	bool set_copyright_credit = false;
	bool set_copyright_source = false;
	std::string copyright_source;
	bool set_copyright_creator = false;
	std::string copyright_creator;
	bool set_copyright_notice = false;
	std::string copyright_notice;
	bool set_copyright_url = false;
	std::string copyright_url;

	bool set_artist = false;
	std::string artist;
	bool set_caption = false;
	std::string caption;
	bool set_album = false;
	std::string album;
	bool set_album_artist = false;
	std::string album_artist;
	bool set_genre = false;
	std::string genre;
	bool set_tv_show = false;
	std::string tv_show;

	// Metadata task field selection. The values these apply to are per-run, but which fields are in
	// play is a working focus that should survive the view and the session.
	bool set_title = false;
	bool set_comment = false;
	bool set_synopsis = false;
	bool set_rating = false;
	bool set_year = false;
	// The stored keys are legacy: set_created has always selected the Original date, so renaming the
	// key would silently drop the field selection of every existing user.
	bool set_original = false;
	bool set_created = false;
	bool set_episode = false;
	bool set_season = false;
	bool set_track = false;
	bool set_disk = false;

	// Edit description's selection: the description alone. Every other field the metadata task last had
	// ticked is cleared, or a run meant for the description would also write those - a capture date of
	// today, a rating of none.
	void select_only_description();

	bool show_hidden = false;
	bool reuse_existing_window = true;
	bool show_debug_info = false;
	bool confirm_deletions = false;
	// Only single-item rotations honour this; rotating several items is always confirmed.
	bool confirm_rotations = false;
	bool first_run_today = false;
	bool first_run_ever = false;
	// docs/design.md#navigation-and-search: the profile has read its collection to the end once, so Items no longer
	// says that it is reading it for the first time. A profile that ran before this was kept counts as having done so.
	bool collection_read = false;
	bool show_rotated = false;
	bool show_results = false;
	bool create_originals = false;
	// How Edit writes a copy of a video or a sound file: an MP4 with its index before its media, and a damaged file as
	// far as it can be read, rather than not at all.
	bool media_index_first = false;
	bool media_repair = false;
#ifndef DIFFRACTOR_PACKAGE_UPDATES
	bool check_for_updates = false;
#endif
#ifndef WINSTORE
	bool send_crash_dumps = false;
#endif
	repeat_mode repeat = repeat_mode::repeat_none;
	zoom_navigator_mode zoom_navigator = zoom_navigator_mode::auto_hide;
	// Which subtitles a video opens with, and in what language: empty means the language the app is shown in.
	subtitle_mode subtitles = subtitle_mode::foreign;
	std::string subtitle_language;
	// Whether a video's details are read from the .nfo a media manager keeps beside it. Opt-in.
	bool read_nfo = false;
	bool auto_play = false;
	bool auto_advance = false;
	bool scale_up = false;
	bool highlight_large_items = false;
	bool sort_dates_descending = false;
	// #269: stepping on from the last item, or back from the first, stays there rather than starting again at the
	// other end. Off, as stepping always was, until chosen in Options.
	bool stop_at_ends = false;
	// docs/design.md#selection-and-viewing: what On this day leaves out, one a line - folders, each with every folder
	// in it, and people by name. on_this_day_exclusions_of reads them.
	std::string on_this_day_folders;
	std::string on_this_day_people;
	// Name and size remember their own directions: names from Z to A, and sizes smallest first, rather than the reverse.
	bool sort_names_descending = false;
	bool sort_sizes_ascending = false;
	bool show_sidebar = false;
	// Shows the selection full screen on another monitor while the window shows its details beside it.
	bool show_other_screen = false;
	// docs/design.md#another-screen: the monitor it shows on, by its platform::monitor id, with the name Options gave it
	// when it was chosen, to show while it is away; empty for the first other one. And whether a line there names the
	// picture's date, place and people.
	std::string other_screen;
	std::string other_screen_name;
	bool other_screen_captions = false;
	bool use_gpu = false;
	bool use_d3d11va = false;
	bool use_yuv = false;
	bool force_available_version = false;
	bool large_font = false;
	bool verbose_metadata = false;
	bool raw_preview = true;
	uint32_t detail_items = true;

	// Whether items of this media type draw as a detail list rather than thumbnails. Held as a
	// bitmask over group_key_type so the choice survives both a search that recreates the groups
	// and a restart (issue #229). Every reader and writer goes through these two accessors so the
	// bit rule cannot drift between the command, the group and the settings store.
	bool is_detail_display(group_key_type type) const;
	void set_detail_display(group_key_type type, bool detail);
	bool show_shadow = true;
	bool last_played_pos = true;
	bool show_help_tooltips = true;

	struct sidebar_t
	{
		bool show_total_items = false;
		bool show_history = false;
		bool show_world_map = false;
		bool show_drives = false;
		bool show_favorite_searches = false;
		bool show_tags = false;
		bool show_ratings = false;
		bool show_labels = false;
		bool show_favorite_tags_only = false;
		int history_start_year = 0;
		int width = 0; // user-set sidebar width in logical pixels; 0 = auto (preferred width)
	} sidebar;

	// What Explore's left half shows, as the user last chose: the calendar of every year, or Places, the globe.
	struct explore_t
	{
		bool calendar = false;
	} explore;

	struct import_t
	{
		std::string destination_path;
		std::string source_path;
		std::string source_filter;
		std::string dest_folder_structure;
		bool is_move = false;
		bool set_created_date = false;
		bool ignore_previous = false;
		bool rename_different_attributes = false;
		collision_policy collision = collision_policy::skip;
	} import;

	struct sync_t
	{
		std::string local_path;
		std::string remote_path;
		bool sync_collection = false;
		bool sync_local_remote = false;
		bool sync_remote_local = false;
		bool sync_delete_local = false;
		bool sync_delete_remote = false;
		collision_policy collision = collision_policy::skip;
	} sync;

	struct
	{
		bool maximize = false;
	} desktop_background;

	// What Share and Email each let the user change about the files that leave the app. Each keeps
	// its own: an email draft wants small attachments, while a share usually goes somewhere that
	// wants the original.
	struct outgoing_choices_t
	{
		bool zip = false;
		bool limit = false;
		bool convert = false;
		int max_side = 0;
	};

	struct email_t : outgoing_choices_t
	{
		std::string to;
		std::string subject;
		std::string message;
	} email;

	outgoing_choices_t share;

	struct convert_t
	{
		bool to_jpeg = false;
		bool to_png = false;
		bool to_webp = false;
		bool to_jxl = false;
		bool to_avif = false;
		int jpeg_quality = 0;
		int webp_quality = 0;
		bool webp_lossless = false;
		int jxl_quality = 0;
		bool jxl_lossless = false;
		int avif_quality = 0;
		bool avif_lossless = false;
		bool limit_dimension = false;
		int max_side = 0;
		collision_policy collision = collision_policy::block_run;
	} convert;

	struct rename_t
	{
		std::string name_template;
		std::string start_seq;
		collision_policy collision = collision_policy::block_run;
	} rename;

	struct index_t
	{
		bool pictures = false;
		bool video = false;
		bool music = false;
		bool drop_box = false;
		bool onedrive_pictures = false;
		bool onedrive_video = false;
		bool onedrive_music = false;

		std::string more_folders;
		// What each collection folder holds, one per line as "kind<TAB>folder": personal, films_tv or music.
		// A folder not listed is automatic - its names decide.
		std::string library_types;
		// The collection folders taken without their subfolders, one per line: only the files directly in each are
		// members, unless another collection folder reaches them. A folder not listed takes its subfolders.
		std::string without_subfolders;

		bool operator==(const index_t&) const = default;
	} collection;

	// docs/faces.md#31-turning-it-on-and-off: face search is off until the user turns it on, reading photos, videos or
	// both, and a pause lasts across restarts until the user resumes.
	struct faces_t
	{
		static constexpr int min_tile_size = 64;
		static constexpr int max_tile_size = 224;
		static constexpr int default_tile_size = 104;
		bool photos = false;
		bool videos = false;
		bool paused = false;
		// The width of the People pane in device-independent pixels; 0 for its default.
		int groups_width = 0;
		int tile_size = default_tile_size;
		// docs/faces.md#95-naming-a-face: naming a picture's only face goes on to the next picture.
		bool next_after_naming = false;

		bool is_on() const { return photos || videos; }
		bool operator==(const faces_t&) const = default;
	} faces;

	// The favourite searches and the headings between them, in the order the sidebar lists them.
	std::vector<favorite_search> favorite_searches;

	gps_coordinate default_location;

	// Locate view: restrict the selector strip to items still missing a location.
	bool locate_only_without_location = false;
};

extern settings_t setting;

// Where the caches that can be rebuilt - the index and the map's tiles - are written: the user's own, or with
// -profile:<folder>, that folder, so a tutorial or test run neither reads nor changes the user's collection, settings
// or index. The settings themselves are platform::settings(), which use_profile_folder keeps in that folder too.
core::folder_path app_cache_folder();
// Where what the user made and nothing rebuilds is kept - the face database (docs/faces.md#64-the-face-database):
// the application's own data folder, or the -profile folder.
core::folder_path app_data_folder();
void use_profile_folder(core::folder_path folder);

// Hands the renderer its YUV latch from setting.use_yuv, and keeps it there when a driver fault
// clears it: a backend reads render::yuv_textures_allowed when it starts and calls render::on_yuv_fault.
void connect_yuv_latch();

std::vector<std::string_view> split_collection_folders(std::string_view text);

// docs/design.md#selection-and-viewing: what On this day leaves out, as the settings hold it - the folders and the
// people, one a line, each trimmed, the empty lines dropped.
df::on_this_day_exclusions on_this_day_exclusions_of(const settings_t& s);

// The collection roots the settings name, includes and excludes alike. Defined with the index
// workers that start from it; the Movie command line reads the same roots to search the collection.
df::index_roots index_folders(const settings_t::index_t& collection);

// The collection folders taken without their subfolders, from the text that stores them, and that text.
core::unique_folders parse_folders_without_subfolders(std::string_view text);
std::string format_folders_without_subfolders(const std::vector<core::folder_path>& folders);

// The library kind of each folder the collection settings give one, and the text that stores them.
std::vector<std::pair<core::folder_path, prop::library_kind>> parse_library_types(std::string_view text);
std::string format_library_types(const std::vector<std::pair<core::folder_path, prop::library_kind>>& kinds);
std::string_view library_kind_key(prop::library_kind kind);
