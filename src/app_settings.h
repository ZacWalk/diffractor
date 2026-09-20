// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Application settings and configuration. Defines all persistent user preferences
// including display options, collection folders, and import/sync settings.

#ifndef DF_APP_SETTINGS_H
#define DF_APP_SETTINGS_H

#include "av_subtitle.h"
#include "df_base.h"
#include "model_property.h"
#include "model_location.h"
#include "util_interfaces.h"

#ifdef __cplusplus
extern "C"
{
#endif

typedef struct df_on_this_day_exclusions df_on_this_day_exclusions;
typedef struct df_index_roots df_index_roots;

static const char DF_DEFAULT_CUSTOM_FOLDER_STRUCTURE[] = "{year}\\{created}";

/* Volume boost above 100%. The device volume caps at 100%, so the 100%..200%
   setting range maps onto a 1x..DF_MEDIA_VOLUME_BOOST_GAIN software gain - large
   enough to lift very quiet sources well above unity. */
enum
{
	DF_MEDIA_VOLUME_BOOST = 2000
};

static const double DF_MEDIA_VOLUME_BOOST_GAIN = 8.0;

typedef enum df_zoom_navigator_mode
{
	DF_ZOOM_NAVIGATOR_MODE_AUTO_HIDE = 0,
	DF_ZOOM_NAVIGATOR_MODE_PINNED,
	DF_ZOOM_NAVIGATOR_MODE_OFF
} df_zoom_navigator_mode;

static inline bool df_is_valid_zoom_navigator_mode(uint32_t value)
{
	return value <= (uint32_t)DF_ZOOM_NAVIGATOR_MODE_OFF;
}

static inline bool df_is_valid_subtitle_mode(uint32_t value)
{
	return value <= (uint32_t)DF_SUBTITLE_MODE_FOREIGN;
}

/* Issue #227: the default sidebar (favorite) tags must be seeded only on the very first
   run, never again. `favorite_tags` is persisted as a single string, so an empty saved
   value is otherwise indistinguishable from "never configured" and the defaults get
   re-injected on every launch, resurrecting tags the user deliberately removed. The
   persisted `favorite_tags_initialized` flag records that the user has configured
   favorites at least once; after that an empty list is respected. Existing installations
   created before the flag was added are also treated as initialized, including when their
   saved list is empty. Returns true only for a newly-created settings root with no favorites. */
static inline bool df_should_seed_default_favorite_tags(bool initialized, bool current_is_empty,
                                                        bool settings_root_created)
{
	return !initialized && current_is_empty && settings_root_created;
}

/* A favourite search the sidebar lists, or a heading between groups of them. A heading names the favourites after
   it and is not a search: it has no path and opens nothing. Strings are interned. */
typedef struct df_favorite_search
{
	dd_string title;
	dd_string path;
	bool heading;
} df_favorite_search;

typedef struct df_favorite_search_view
{
	const df_favorite_search* p;
	size_t len;
} df_favorite_search_view;

/* The ten slots a profile kept its favourites in before they were a list, as the list: in order, with an empty slot
   left out and one without a title kept as it is. The built-in Christmas favourite is corrected while it is exactly
   the old default; one the user edited is left alone. out must be initialized with stride sizeof(df_favorite_search). */
dd_status df_favorites_from_slots(df_favorite_search_view slots, df_array* out);

/* The favourites as Options edits them, one a line: [Title](search or folder), or # and a heading. A line that is
   neither is a favourite named after the search it holds. Writes into out and sets *len. */
dd_status df_format_favorite_searches(df_favorite_search_view favorites, dd_slice_u8 out, size_t* len);

/* Parses text into out (initialized with stride sizeof(df_favorite_search)); strings are interned. */
dd_status df_parse_favorite_searches(dd_string text, df_array* out);

/* A start is "settled" once the window is up and the message loop has gone idle at least once.
   Anything that crashes before that repeats on every relaunch with no user action to blame it on,
   and the user has nothing to click to escape it. After this many consecutive starts that never
   settled, the next one reverts presentation to defaults and turns the graphics path off. Two,
   because one unsettled start is also what an ordinary kill or power loss during launch looks like. */
enum
{
	DF_MAX_UNSETTLED_STARTS = 2
};

static inline bool df_should_start_safe(uint32_t unsettled_starts)
{
	return unsettled_starts >= DF_MAX_UNSETTLED_STARTS;
}

typedef struct df_startup_history
{
	bool safe_start;
	bool record;
	uint32_t next_unsettled;
} df_startup_history;

/* The count is shared by every Diffractor process, and launches routinely overlap - Explorer starts
   one process per selected file. Only the process holding the startup scope counts its attempt, so
   several at once cannot add up to a crash history that never happened. */
static inline df_startup_history df_decide_startup(bool owns_startup_scope, uint32_t unsettled_starts)
{
	df_startup_history h = {false, false, unsettled_starts};
	if (!owns_startup_scope)
	{
		return h;
	}
	h.safe_start = df_should_start_safe(unsettled_starts);
	h.record = true;
	h.next_unsettled = unsettled_starts + 1;
	return h;
}

/* ---- Settings limits and capacities -------------------------------------------------------------------------- */

enum
{
	DF_ITEM_SPLITTER_MAX = 10000,
	DF_ITEM_SCALE_COUNT = 8,
	DF_ITEM_SCALE_POSITION_MAX = 100,
	DF_VIEW_SPLITTER_MAX = 10000,
	DF_VIEW_SPLITTER_COUNT = 8,
	DF_MIN_SLIDESHOW_DELAY = 1,
	DF_MAX_SLIDESHOW_DELAY = 30,
	DF_MIN_SEEK_STEP = 1,
	DF_MAX_SEEK_STEP = 60,
	DF_FACES_MIN_TILE_SIZE = 64,
	DF_FACES_MAX_TILE_SIZE = 224,
	DF_FACES_DEFAULT_TILE_SIZE = 104
};

/* ---- Nested settings structs --------------------------------------------------------------------------------- */

typedef struct df_settings_sidebar
{
	bool show_total_items;
	bool show_history;
	bool show_world_map;
	bool show_drives;
	bool show_favorite_searches;
	bool show_tags;
	bool show_ratings;
	bool show_labels;
	bool show_favorite_tags_only;
	int32_t history_start_year;
	int32_t width; /* user-set sidebar width in logical pixels; 0 = auto (preferred width) */
} df_settings_sidebar;

/* What Explore's left half shows, as the user last chose: the calendar of every year, or Places, the globe. */
typedef struct df_settings_explore
{
	bool calendar;
} df_settings_explore;

typedef struct df_settings_import
{
	char destination_path[DF_PATH_CAP];
	char source_path[DF_PATH_CAP];
	char source_filter[DF_LINE_CAP];
	char dest_folder_structure[DF_LINE_CAP];
	bool is_move;
	bool set_created_date;
	bool ignore_previous;
	bool rename_different_attributes;
	df_collision_policy collision;
} df_settings_import;

typedef struct df_settings_sync
{
	char local_path[DF_PATH_CAP];
	char remote_path[DF_PATH_CAP];
	bool sync_collection;
	bool sync_local_remote;
	bool sync_remote_local;
	bool sync_delete_local;
	bool sync_delete_remote;
	df_collision_policy collision;
} df_settings_sync;

typedef struct df_settings_desktop_background
{
	bool maximize;
} df_settings_desktop_background;

/* What Share and Email each let the user change about the files that leave the app. Each keeps
   its own: an email draft wants small attachments, while a share usually goes somewhere that
   wants the original. */
typedef struct df_settings_outgoing_choices
{
	bool zip;
	bool limit;
	bool convert;
	int32_t max_side;
} df_settings_outgoing_choices;

typedef struct df_settings_email
{
	bool zip;
	bool limit;
	bool convert;
	int32_t max_side;
	char to[DF_LINE_CAP];
	char subject[DF_LINE_CAP];
	char message[DF_MESSAGE_TEXT_CAP];
} df_settings_email;

typedef struct df_settings_convert
{
	bool to_jpeg;
	bool to_png;
	bool to_webp;
	bool to_jxl;
	bool to_avif;
	int32_t jpeg_quality;
	int32_t webp_quality;
	bool webp_lossless;
	int32_t jxl_quality;
	bool jxl_lossless;
	int32_t avif_quality;
	bool avif_lossless;
	bool limit_dimension;
	int32_t max_side;
	df_collision_policy collision;
} df_settings_convert;

typedef struct df_settings_rename
{
	char name_template[DF_LINE_CAP];
	char start_seq[DF_SHORT_TEXT_CAP];
	df_collision_policy collision;
} df_settings_rename;

typedef struct df_settings_index
{
	bool pictures;
	bool video;
	bool music;
	bool drop_box;
	bool onedrive_pictures;
	bool onedrive_video;
	bool onedrive_music;

	char more_folders[DF_TAGS_TEXT_CAP];
	/* What each collection folder holds, one per line as "kind<TAB>folder": personal, films_tv or music.
	   A folder not listed is automatic - its names decide. */
	char library_types[DF_TAGS_TEXT_CAP];
	/* The collection folders taken without their subfolders, one per line: only the files directly in each are
	   members, unless another collection folder reaches them. A folder not listed takes its subfolders. */
	char without_subfolders[DF_TAGS_TEXT_CAP];
} df_settings_index;

/* docs/faces.md#31-turning-it-on-and-off: face search is off until the user turns it on, reading photos, videos or
   both, and a pause lasts across restarts until the user resumes. */
typedef struct df_settings_faces
{
	bool photos;
	bool videos;
	bool paused;
	/* The width of the People pane in device-independent pixels; 0 for its default. */
	int32_t groups_width;
	int32_t tile_size;
	/* docs/faces.md#95-naming-a-face: naming a picture's only face goes on to the next picture. */
	bool next_after_naming;
} df_settings_faces;

static inline bool df_settings_faces_is_on(const df_settings_faces* f)
{
	return f->photos || f->videos;
}

/* ---- Main settings struct ------------------------------------------------------------------------------------ */

typedef struct df_settings
{
	int32_t view_splitter_positions[DF_VIEW_SPLITTER_COUNT];
	int32_t strip_splitter_pos;

	ld_size thumbnail_max_dimension;
	int32_t media_volume;
	int32_t slideshow_delay;
	int32_t seek_step;
	int32_t item_scale;
	int32_t item_scale_position;
	int32_t item_splitter_pos;
	int32_t min_show_update_day;

	int32_t jpeg_save_quality;
	int32_t webp_quality;
	bool webp_lossless;
	int32_t jxl_quality;
	bool jxl_lossless;
	int32_t avif_quality;
	bool avif_lossless;

	char write_folder[DF_PATH_CAP];
	char available_version[DF_SHORT_TEXT_CAP];
	char available_test_version[DF_SHORT_TEXT_CAP];
	char favorite_tags[DF_TAGS_TEXT_CAP];
	bool favorite_tags_initialized;
	char language[DF_SHORT_TEXT_CAP];
	char sound_device[DF_LINE_CAP];
	char copyright_credit[DF_LINE_CAP];
	bool set_copyright_credit;
	bool set_copyright_source;
	char copyright_source[DF_LINE_CAP];
	bool set_copyright_creator;
	char copyright_creator[DF_LINE_CAP];
	bool set_copyright_notice;
	char copyright_notice[DF_LINE_CAP];
	bool set_copyright_url;
	char copyright_url[DF_LINE_CAP];

	bool set_artist;
	char artist[DF_LINE_CAP];
	bool set_caption;
	char caption[DF_LINE_CAP];
	bool set_album;
	char album[DF_LINE_CAP];
	bool set_album_artist;
	char album_artist[DF_LINE_CAP];
	bool set_genre;
	char genre[DF_LINE_CAP];
	bool set_tv_show;
	char tv_show[DF_LINE_CAP];

	/* Metadata task field selection. The values these apply to are per-run, but which fields are in
	   play is a working focus that should survive the view and the session. */
	bool set_title;
	bool set_comment;
	bool set_synopsis;
	bool set_rating;
	bool set_year;
	/* The stored keys are legacy: set_created has always selected the Original date, so renaming the
	   key would silently drop the field selection of every existing user. */
	bool set_original;
	bool set_created;
	bool set_episode;
	bool set_season;
	bool set_track;
	bool set_disk;

	bool show_hidden;
	bool reuse_existing_window;
	bool show_debug_info;
	bool confirm_deletions;
	/* Only single-item rotations honour this; rotating several items is always confirmed. */
	bool confirm_rotations;
	bool first_run_today;
	bool first_run_ever;
	/* docs/product.md#navigation-and-search: the profile has read its collection to the end once, so Items no longer
	   says that it is reading it for the first time. A profile that ran before this was kept counts as having done so. */
	bool collection_read;
	bool show_rotated;
	bool show_results;
	bool create_originals;
	/* How Edit writes a copy of a video or a sound file: an MP4 with its index before its media, and a damaged file as
	   far as it can be read, rather than not at all. */
	bool media_index_first;
	bool media_repair;
	bool check_for_updates;
	bool send_crash_dumps;
	df_repeat_mode repeat;
	df_zoom_navigator_mode zoom_navigator;
	/* Which subtitles a video opens with, and in what language: empty means the language the app is shown in. */
	df_subtitle_mode subtitles;
	char subtitle_language[DF_SHORT_TEXT_CAP];
	/* Whether a video's details are read from the .nfo a media manager keeps beside it. Opt-in. */
	bool read_nfo;
	bool auto_play;
	bool auto_advance;
	bool scale_up;
	bool highlight_large_items;
	bool sort_dates_descending;
	/* #269: stepping on from the last item, or back from the first, stays there rather than starting again at the
	   other end. Off, as stepping always was, until chosen in Options. */
	bool stop_at_ends;
	/* docs/product.md#selection-and-viewing: what On this day leaves out, one a line - folders, each with every folder
	   in it, and people by name. df_on_this_day_exclusions_of reads them. */
	char on_this_day_folders[DF_TAGS_TEXT_CAP];
	char on_this_day_people[DF_TAGS_TEXT_CAP];
	/* Name and size remember their own directions: names from Z to A, and sizes smallest first, rather than the
	   reverse. */
	bool sort_names_descending;
	bool sort_sizes_ascending;
	bool show_sidebar;
	/* Shows the selection full screen on another monitor while the window shows its details beside it. */
	bool show_other_screen;
	/* docs/product.md#another-screen: the monitor it shows on, by its pf_monitor id, with the name Options gave it
	   when it was chosen, to show while it is away; empty for the first other one. And whether a line there names the
	   picture's date, place and people. */
	char other_screen[DF_SHORT_TEXT_CAP];
	char other_screen_name[DF_SHORT_TEXT_CAP];
	bool other_screen_captions;
	bool use_gpu;
	bool use_d3d11va;
	bool use_yuv;
	bool force_available_version;
	bool large_font;
	bool verbose_metadata;
	bool raw_preview;
	uint32_t detail_items;

	/* The columns every details list hides, by name - "size dimensions" - as their headings' menu hides and shows
	   them; df_is_detail_column_hidden reads it. */
	char hidden_detail_columns[DF_LINE_CAP];
	bool show_shadow;
	bool last_played_pos;
	bool show_help_tooltips;

	df_settings_sidebar sidebar;
	df_settings_explore explore;
	df_settings_import import;
	df_settings_sync sync;
	df_settings_desktop_background desktop_background;
	df_settings_email email;
	df_settings_outgoing_choices share;
	df_settings_convert convert;
	df_settings_rename rename;
	df_settings_index collection;
	df_settings_faces faces;

	/* The favourite searches and the headings between them, in the order the sidebar lists them.
	   df_array of df_favorite_search. */
	df_array favorite_searches;

	df_gps default_location;

	/* Locate view: restrict the selector strip to items still missing a location. */
	bool locate_only_without_location;
} df_settings;

/* The one static settings instance. Initialized to defaults on first call or after df_settings_reset(). UI thread
   during startup/options; read-only fields may be read by workers after read. */
df_settings* df_setting(void);

/* Supply in-memory settings to an isolated test, without initializing the user-specific defaults. NULL restores
   normal lookup. Set only when no application threads are running. */
void df_settings_set_test_instance(df_settings* instance);

/* Resets the static settings instance to first-run defaults (frees any existing favorite_searches array first).
   For startup and tests. UI thread. */
void df_settings_reset(void);

/* Reads settings from pf_settings(). With no run going (a test) pf_settings() is null: leaves defaults intact.
   UI thread. */
void df_settings_read(void);

/* Writes settings to pf_settings(). With no run going (a test) pf_settings() is null: does nothing.
   UI thread. */
void df_settings_write(void);

/* Restores every setting that decides what the window puts on screen, and forces the graphics
   path off. Used only by a safe start, so it must not touch anything the user cannot re-reach
   from the UI afterwards: collection roots, recent lists, copyright and task fields all stay. */
void df_settings_reset_presentation(void);

/* The DF_ITEM_SCALE_COUNT snap dimensions, computed on first use. */
const int32_t* df_item_scale_snaps(void);
int32_t df_settings_item_scale_dimension(const df_settings* self);
/* Where the size slider stands: the stored position, or the snap the stored size names when the
   slider has never been moved. */
int32_t df_settings_item_scale_slider_position(const df_settings* self);
void df_settings_set_item_scale_position(df_settings* self, int32_t position);
/* Steps to the next snap in the direction given. Past the last one it stays put, unless wrap asks
   for the cycle the toggle button makes. */
void df_settings_step_item_scale(df_settings* self, int32_t direction, bool wrap);

/* Width of a tool view's controls panel, as a share of the resizable width in
   DF_VIEW_SPLITTER_MAX units. Each view keeps its own position; zero means never dragged, so
   the view still gets its default proportion. */
int32_t df_settings_view_splitter(const df_settings* self, df_view_type view);
bool df_settings_set_view_splitter(df_settings* self, df_view_type view, int32_t pos);

/* Whether items of this media type (df_group_key_type bit) draw as a detail list rather than thumbnails. Held as a
   bitmask so the choice survives both a search that recreates the groups and a restart (issue #229). */
bool df_settings_is_detail_display(const df_settings* self, uint32_t type);
void df_settings_set_detail_display(df_settings* self, uint32_t type, bool detail);

/* Where the caches that can be rebuilt - the index and the map's tiles - are written: the user's own, or with
   -profile:<folder>, that folder, so a tutorial or test run neither reads nor changes the user's collection, settings
   or index. Writes into storage and sets *folder. */
dd_status df_app_cache_folder(dd_slice_u8 storage, dd_string* folder);
/* Where what the user made and nothing rebuilds is kept - the face database (docs/faces.md#64-the-face-database):
   the application's own data folder, or the -profile folder. Writes into storage and sets *folder. */
dd_status df_app_data_folder(dd_slice_u8 storage, dd_string* folder);
/* Keeps settings, caches and data in folder from now on; an empty folder goes back to the user's own. False when the
   folder's path does not fit, and then the user's own are used. */
bool df_use_profile_folder(dd_string folder);
struct sys_settings* df_settings_store(void);
void df_settings_store_close(void);

/* Hands the YUV latch its initial state from df_setting()->use_yuv, and keeps it there when a driver fault
   clears it. */
void df_connect_yuv_latch(void);
bool df_yuv_textures_allowed(void);
void df_on_yuv_fault(void);

/* Splits multi-line collection folders text into parts (views of text). Writes into parts and sets *count. */
dd_status df_split_collection_folders(dd_string text, dd_slice_string parts, size_t* count);

/* docs/product.md#selection-and-viewing: what On this day leaves out, as the settings hold it - the folders and the
   people, one a line, each trimmed, the empty lines dropped. */
dd_status df_on_this_day_exclusions_of(const df_settings* s, df_on_this_day_exclusions* out);

/* The collection roots the settings name, includes and excludes alike. Defined with the index
   workers that start from it; the Movie command line reads the same roots to search the collection. */
df_index_roots df_index_folders(const df_settings_index* collection);

/* The collection folders taken without their subfolders, from the text that stores them (out initialized with stride
   sizeof(dd_string), interned and deduplicated), and formatted back to text. */
dd_status df_parse_folders_without_subfolders(dd_string text, df_array* out);
dd_status df_format_folders_without_subfolders(dd_view_string folders, dd_slice_u8 out, size_t* len);

typedef struct df_library_type_entry
{
	dd_string folder; /* interned */
	df_library_kind kind;
} df_library_type_entry;

typedef struct df_library_type_entry_view
{
	const df_library_type_entry* p;
	size_t len;
} df_library_type_entry_view;

/* The library kind of each folder the collection settings give one (out initialized with stride
   sizeof(df_library_type_entry)), and formatted back to text. */
dd_status df_parse_library_types(dd_string text, df_array* out);
dd_status df_format_library_types(df_library_type_entry_view kinds, dd_slice_u8 out, size_t* len);
dd_string df_library_kind_key(df_library_kind kind);

void df_set_yuv_textures_allowed(bool allowed);

#ifdef __cplusplus
}
#endif

#endif
