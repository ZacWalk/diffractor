// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The Options view: every setting the user can change, on one page that fills the window, in the
// sections a user looks for - the collection first, then viewing and playback, the sidebar, editing and
// saving, and general settings - each under its own shaded header, with UI_FORM bound to the edited settings
// copy where it fits and labels/buttons/repeaters where it does not.

#include "view_options.h"

#include "app.h"
#include "app_command_ids.h"
#include "app_dialogs.h"
#include "app_commands.h"
#include "app_icons.h"
#include "app_text.h"
#include "app_util.h"
#include "app_version.h"
#include "libdesktop/platform/audio.h"
#include "libdesktop/platform/data.h"
#include "libdesktop/platform/dialogs.h"
#include "libdesktop/platform/shell.h"
#include "libdesktop/platform/system.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/instance.h"
#include "libdesktop/sys/known.h"
#include "libdesktop/sys/launch.h"
#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/text/compare.h"
#include "model.h"
#include "model_index.h"
#include "ui_dialog.h"
#include "view_faces.h"

#include <stdio.h>

static const dd_string DF_OPTIONS_DOCS_URL = DD_STR("https://www.diffractor.com/docs");

enum
{
	OPT_VIEW_PAD = 12,
	OPT_CARD_GAP = 12,
	OPT_PAGE_WIDTH = 1400,
	OPT_MAX_FOLDER_CHOICES = 32,
	OPT_MAX_CHOICES = 64
};

/* ---- Control IDs --------------------------------------------------------------------------------------------- */

enum
{
	OPT_ID_SCROLL = 1,
	OPT_ID_COL_HEADER_ICON,
	OPT_ID_COL_HEADER_TITLE,
	OPT_ID_COL_HEADER_DESC,
	OPT_ID_COL_INFO_LINK,
	OPT_ID_COL_LOCAL_PICTURES,
	OPT_ID_COL_LOCAL_VIDEO,
	OPT_ID_COL_LOCAL_MUSIC,
	OPT_ID_COL_LOCAL_OD_PICTURES,
	OPT_ID_COL_LOCAL_OD_VIDEO,
	OPT_ID_COL_LOCAL_OD_MUSIC,
	OPT_ID_COL_LOCAL_DROPBOX,
	OPT_ID_COL_MORE_LABEL,
	OPT_ID_COL_MORE_EDIT,
	OPT_ID_COL_ADD_FOLDER,
	OPT_ID_COL_FOLDERS_TITLE,
	OPT_ID_COL_FOLDERS_HELP,
	OPT_ID_COL_FOLDERS_EMPTY,
	OPT_ID_COL_FOLDERS_REPEAT,
	OPT_ID_COL_FOLDER_PATH,
	OPT_ID_COL_FOLDER_CHECK,
	OPT_ID_COL_FOLDER_KIND,
	OPT_ID_COL_FOLDER_ROW,
	OPT_ID_COL_READ_NFO,
	OPT_ID_COL_NFO_HELP,
	OPT_ID_MAINT_TITLE,
	OPT_ID_MAINT_TEXT,
	OPT_ID_MAINT_HELP,
	OPT_ID_MAINT_COMPACT,
	OPT_ID_FACES_TITLE,
	OPT_ID_FACES_PHOTOS,
	OPT_ID_FACES_VIDEOS,
	OPT_ID_FACES_LOCAL,
	OPT_ID_FACES_DELETE,
	OPT_ID_VIEW_HEADER_ICON,
	OPT_ID_VIEW_HEADER_TITLE,
	OPT_ID_VIEW_HEADER_DESC,
	OPT_ID_FORM_VIEWING,
	OPT_ID_SIDEBAR_HEADER,
	OPT_ID_SIDEBAR_HEADER_ICON,
	OPT_ID_SIDEBAR_HEADER_TITLE,
	OPT_ID_SIDEBAR_HEADER_DESC,
	OPT_ID_FORM_SIDEBAR,
	OPT_ID_EDIT_HEADER_ICON,
	OPT_ID_EDIT_HEADER_TITLE,
	OPT_ID_EDIT_HEADER_DESC,
	OPT_ID_FORM_EDITING,
	OPT_ID_GEN_HEADER_ICON,
	OPT_ID_GEN_HEADER_TITLE,
	OPT_ID_GEN_HEADER_DESC,
	OPT_ID_FORM_GENERAL,
	OPT_KIND_FIRST,
	OPT_ID_FORM_SORT = OPT_KIND_FIRST + DF_LIBRARY_KIND_MUSIC + 1,
	OPT_ID_FORM_PLAYBACK,
	OPT_ID_FORM_ON_THIS_DAY,
	OPT_ID_SEARCHES,
	OPT_ID_TAGS,
	OPT_ID_FORM_ENCODING,
	OPT_ID_FORM_UPDATES,
	OPT_ID_FORM_ADVANCED
};

typedef enum opt_form_slot
{
	OPT_VIEWING,
	OPT_SORT,
	OPT_PLAYBACK,
	OPT_ON_THIS_DAY,
	OPT_SIDEBAR,
	OPT_EDITING,
	OPT_ENCODING,
	OPT_GENERAL,
	OPT_UPDATES,
	OPT_ADVANCED,
	OPT_FORM_COUNT
} opt_form_slot;

enum
{
	OPT_TIMER_SHOW_SECTION = 1
};

/* ---- Folder choice & form backing struct --------------------------------------------------------------------- */

typedef struct opt_folder_row
{
	ui_box_state group;
	ui_label_state path_label;
	char path_text[DF_PATH_CAP];
	ui_check_state subfolders_check;
	ui_dropdown_state kind_dropdown;
	dd_string folder; /* interned */
	bool is_root;
} opt_folder_row;

typedef struct opt_form_data
{
	df_settings settings;
	char on_this_day_folders[DF_TAGS_TEXT_CAP];
	char on_this_day_people[DF_TAGS_TEXT_CAP];
	char favorite_searches[DF_TAGS_TEXT_CAP];
	uint32_t subtitles_mode;
	uint32_t repeat_mode;
	uint32_t navigator_mode;
	uint32_t language_idx;
	uint32_t subtitle_language_idx;
	uint32_t sound_device_idx;
	uint32_t screen_idx;
} opt_form_data;

typedef struct df_view_options_state
{
	ui_view view;
	ui_scroll_state scroll;

	ui_box_state col_header;
	ui_box_state local_card;
	ui_box_state custom_card;
	ui_box_state library_card;
	ui_box_state maint_card;
	ui_box_state faces_card;
	ui_label_state local_title;
	ui_canvas_state col_icon;
	ui_label_state col_title;
	ui_label_state col_desc;
	ui_button_state col_link;
	ui_check_state chk_pictures;
	char chk_pictures_buf[DF_PATH_CAP];
	ui_check_state chk_video;
	char chk_video_buf[DF_PATH_CAP];
	ui_check_state chk_music;
	char chk_music_buf[DF_PATH_CAP];
	ui_check_state chk_od_pictures;
	char chk_od_pictures_buf[DF_PATH_CAP];
	ui_check_state chk_od_video;
	char chk_od_video_buf[DF_PATH_CAP];
	ui_check_state chk_od_music;
	char chk_od_music_buf[DF_PATH_CAP];
	ui_check_state chk_dropbox;
	char chk_dropbox_buf[DF_PATH_CAP];
	ui_label_state custom_title;
	ui_label_state more_label;
	ui_edit_state more_edit;
	ui_button_state add_folder;
	char more_buf[DF_TAGS_TEXT_CAP];
	char more_undo[DF_TAGS_TEXT_CAP];
	ui_label_state folders_title;
	ui_label_state folders_help;
	ui_label_state folders_empty;
	ui_repeat_state folders_repeat;
	opt_folder_row folder_rows[OPT_MAX_FOLDER_CHOICES];
	ui_check_state chk_read_nfo;
	ui_label_state nfo_help;

	ui_label_state maint_title;
	ui_label_state maint_text;
	char maint_buf[DF_LINE_CAP];
	ui_label_state maint_help;
	ui_button_state maint_compact;

	ui_label_state faces_title;
	ui_check_state faces_photos;
	ui_check_state faces_videos;
	ui_label_state faces_local;
	ui_icon_state faces_delete_icon;
	ui_button_state faces_delete;

	ui_box_state view_header;
	ui_canvas_state view_icon;
	ui_label_state view_title;
	ui_label_state view_desc;

	ui_box_state sidebar_header;
	ui_canvas_state sidebar_icon;
	ui_label_state sidebar_title;
	ui_label_state sidebar_desc;
	ui_label_state day_title;
	ui_label_state day_help;
	ui_label_state locations_help;
	ui_label_state exclusions_help;
	struct
	{
		ui_box_state panel;
		ui_label_state title;
		ui_label_state help;
		ui_edit_state edit;
		char undo[DF_TAGS_TEXT_CAP];
	} searches, tags;
	ui_label_state tag_spaces;
	ui_label_state tag_quotes;

	ui_box_state edit_header;
	ui_canvas_state edit_icon;
	ui_label_state edit_title;
	ui_label_state edit_desc;

	ui_box_state gen_header;
	ui_canvas_state gen_icon;
	ui_label_state gen_title;
	ui_label_state gen_desc;
	struct
	{
		ui_box_state panel;
		ui_form_state form;
		char buffer[DF_TAGS_TEXT_CAP];
	} cards[OPT_FORM_COUNT];

	opt_form_data form_data;
	df_settings opened;
	df_settings stored_scratch;
	ui_form_field encoding_fields[7];
	bool has_edit;
	uint32_t folder_session;
	bool paused_media;
	df_options_section section;
	df_options_local_folders local;
	char local_storage[7][DF_PATH_CAP];

	char language_codes[OPT_MAX_CHOICES][32];
	ui_form_choice language_choices[OPT_MAX_CHOICES];
	uint32_t language_count;

	pf_audio_device sound_devices[OPT_MAX_CHOICES];
	ui_form_choice sound_choices[OPT_MAX_CHOICES];
	uint32_t sound_count;

	df_options_screen_choice screen_items[OPT_MAX_CHOICES];
	ui_form_choice screen_choices[OPT_MAX_CHOICES];
	uint32_t screen_count;

	ui_form_choice subtitle_lang_choices[OPT_MAX_CHOICES];
	uint32_t form_gen;
	char title_buf[DF_LINE_CAP];
} df_view_options_state;

static uint32_t options_view_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply);

/* ---- Choice tables ------------------------------------------------------------------------------------------- */

static const ui_form_choice repeat_choices[] = {
	{.value = DF_REPEAT_NONE, .label = DF_T_COMMAND_REPEAT_NONE},
	{.value = DF_REPEAT_ONE, .label = DF_T_COMMAND_REPEAT_ONE},
	{.value = DF_REPEAT_ALL, .label = DF_T_COMMAND_REPEAT_ALL},
};

static const ui_form_choice subtitle_mode_choices[] = {
	{.value = DF_SUBTITLE_MODE_FOREIGN, .label = DF_T_SUBTITLE_MODE_FOREIGN},
	{.value = DF_SUBTITLE_MODE_ALWAYS, .label = DF_T_SUBTITLE_MODE_ALWAYS},
	{.value = DF_SUBTITLE_MODE_OFF, .label = DF_T_SUBTITLE_MODE_OFF},
};

static const ui_form_choice navigator_choices[] = {
	{.value = DF_ZOOM_NAVIGATOR_MODE_AUTO_HIDE, .label = DF_T_COMMAND_ZOOM_NAVIGATOR_AUTO_HIDE},
	{.value = DF_ZOOM_NAVIGATOR_MODE_OFF, .label = DF_T_COMMAND_ZOOM_NAVIGATOR_OFF},
};

/* ---- Static UI_FORM field tables ------------------------------------------------------------------------------ */

static const ui_form_field viewing_fields[] = {
	{.label = DF_T_OPTIONS_SHOW_ROTATED,
     .group = DF_T_OPTIONS_VIEWING_TITLE,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.show_rotated),
     .size = sizeof(bool)},
	{.label = DF_T_COMMAND_SCALE_UP,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.scale_up),
     .size = sizeof(bool)},
	{.label = DF_T_COMMAND_HIGHLIGHT_LARGE_ITEMS,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.highlight_large_items),
     .size = sizeof(bool)},
	{.label = DF_T_COMMAND_VIEW_LARGE_FONT,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.large_font),
     .size = sizeof(bool)},
	{.label = DF_T_OPTIONS_SHOW_SHADOW,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.show_shadow),
     .size = sizeof(bool)},
	{.label = DF_T_PREVIEW_SHOW_PREVIEW,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.raw_preview),
     .size = sizeof(bool)},
	{.label = DF_T_SHOW_VERBOSE_METADATA,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.verbose_metadata),
     .size = sizeof(bool)},
	{.label = DF_T_OPTIONS_STOP_AT_ENDS,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.stop_at_ends),
     .size = sizeof(bool)},
	{.label = DF_T_COMMAND_ZOOM_NAVIGATOR,
     .type = UI_TYPE_U32,
     .at = (uint32_t)offsetof(opt_form_data, navigator_mode),
     .size = sizeof(uint32_t),
     .choice_count = 2,
     .choices = navigator_choices},
	{.label = DF_T_COMMAND_OTHER_SCREEN_CAPTIONS,
     .group = DF_T_COMMAND_OTHER_SCREEN,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.other_screen_captions),
     .size = sizeof(bool)},
};

static const ui_form_field sort_fields[] = {
	{.label = DF_T_COMMAND_SORT_DATES_DESCENDING,
     .group = DF_T_COMMAND_MENU_GROUP_SORT,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.sort_dates_descending),
     .size = sizeof(bool)},
	{.label = DF_T_COMMAND_SORT_NAMES_DESCENDING,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.sort_names_descending),
     .size = sizeof(bool)},
	{.label = DF_T_COMMAND_SORT_SIZES_ASCENDING,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.sort_sizes_ascending),
     .size = sizeof(bool)},
};

static ui_form_field playback_fields[] = {
	{.label = DF_T_COMMAND_AUTOPLAY,
     .group = DF_T_OPTIONS_PLAYBACK_TITLE,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.auto_play),
     .size = sizeof(bool)},
	{.label = DF_T_COMMAND_AUTO_ADVANCE,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.auto_advance),
     .size = sizeof(bool)},
	{.label = DF_T_OPTIONS_LAST_PLAYED_POS,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.last_played_pos),
     .size = sizeof(bool)},
	{.label = DF_T_COMMAND_REPEAT_NONE,
     .type = UI_TYPE_U32,
     .at = (uint32_t)offsetof(opt_form_data, repeat_mode),
     .size = sizeof(uint32_t),
     .choice_count = 3,
     .choices = repeat_choices},
	{.label = DF_T_OPTION_SLIDESHOW_DELAY,
     .type = UI_TYPE_I32,
     .flags = UI_FORM_SLIDER,
     .at = (uint32_t)offsetof(opt_form_data, settings.slideshow_delay),
     .size = sizeof(int32_t),
     .min = (double)DF_MIN_SLIDESHOW_DELAY,
     .max = (double)DF_MAX_SLIDESHOW_DELAY,
     .step = 1.0},
	{.label = DF_T_OPTION_SEEK_STEP,
     .type = UI_TYPE_I32,
     .flags = UI_FORM_SLIDER,
     .at = (uint32_t)offsetof(opt_form_data, settings.seek_step),
     .size = sizeof(int32_t),
     .min = (double)DF_MIN_SEEK_STEP,
     .max = (double)DF_MAX_SEEK_STEP,
     .step = 1.0},
	{.label = DF_T_AUDIO_OUTPUT_TITLE,
     .type = UI_TYPE_U32,
     .at = offsetof(opt_form_data, sound_device_idx),
     .size = sizeof(uint32_t)},
	{.label = DF_T_COMMAND_OTHER_SCREEN,
     .type = UI_TYPE_U32,
     .at = offsetof(opt_form_data, screen_idx),
     .size = sizeof(uint32_t)},
	{.label = DF_T_SUBTITLES_TITLE,
     .group = DF_T_SUBTITLES_TITLE,
     .type = UI_TYPE_U32,
     .at = (uint32_t)offsetof(opt_form_data, subtitles_mode),
     .size = sizeof(uint32_t),
     .choice_count = 3,
     .choices = subtitle_mode_choices},
	{.label = DF_T_SUBTITLE_LANGUAGE_LABEL,
     .type = UI_TYPE_U32,
     .at = offsetof(opt_form_data, subtitle_language_idx),
     .size = sizeof(uint32_t)},
};

static const ui_form_field on_this_day_fields[] = {
	{.label = DF_T_COLLECTION_OPTIONS_MORE_FOLDERS,
     .type = UI_TYPE_CHARS,
     .flags = UI_FORM_MULTILINE | UI_FORM_FOLDER,
     .at = (uint32_t)offsetof(opt_form_data, on_this_day_folders),
     .size = DF_TAGS_TEXT_CAP},
	{.label = DF_T_OPTIONS_ON_THIS_DAY_PEOPLE,
     .type = UI_TYPE_CHARS,
     .flags = UI_FORM_MULTILINE,
     .at = (uint32_t)offsetof(opt_form_data, on_this_day_people),
     .size = DF_TAGS_TEXT_CAP},
};

static const ui_form_field sidebar_fields[] = {
	{.label = DF_T_COMMAND_NAV_BAR,
     .group = DF_T_OPTIONS_SIDEBAR_SHOWN_TITLE,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.show_sidebar),
     .size = sizeof(bool)},
	{.label = DF_T_CUSTOMIZE_SHOW_TOTAL,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.sidebar.show_total_items),
     .size = sizeof(bool)},
	{.label = DF_T_CUSTOMIZE_SHOW_HISTORY,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.sidebar.show_history),
     .size = sizeof(bool)},
	{.label = DF_T_CUSTOMIZE_SHOW_WORLD_MAP,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.sidebar.show_world_map),
     .size = sizeof(bool)},
	{.label = DF_T_CUSTOMIZE_SHOW_DRIVES,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.sidebar.show_drives),
     .size = sizeof(bool)},
	{.label = DF_T_CUSTOMIZE_SHOW_SEARCHES,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.sidebar.show_favorite_searches),
     .size = sizeof(bool)},
	{.label = DF_T_CUSTOMIZE_SHOW_TAGS,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.sidebar.show_tags),
     .size = sizeof(bool)},
	{.label = DF_T_OPTION_FAVORITE_TAGS,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.sidebar.show_favorite_tags_only),
     .size = sizeof(bool)},
	{.label = DF_T_CUSTOMIZE_RATINGS,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.sidebar.show_ratings),
     .size = sizeof(bool)},
	{.label = DF_T_CUSTOMIZE_LABELS,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.sidebar.show_labels),
     .size = sizeof(bool)},
	{.label = DF_T_CUSTOMIZE_SHOW_ARTISTS,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.sidebar.show_artists),
     .size = sizeof(bool)},
	{.label = DF_T_CUSTOMIZE_SHOW_ALBUMS,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.sidebar.show_albums),
     .size = sizeof(bool)},
	{.label = DF_T_CUSTOMIZE_SHOW_GENRES,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.sidebar.show_genres),
     .size = sizeof(bool)},
	{.label = DF_T_CUSTOMIZE_SHOW_SHOWS,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.sidebar.show_shows),
     .size = sizeof(bool)},
	{.label = DF_T_CUSTOMIZE_HISTORY_START_YEAR,
     .type = UI_TYPE_I32,
     .at = (uint32_t)offsetof(opt_form_data, settings.sidebar.history_start_year),
     .size = sizeof(int32_t),
     .min = 1900.0,
     .max = 2100.0,
     .step = 1.0},
};

static ui_form_field editing_fields[] = {
	{.label = DF_T_OPTIONS_CONFIRM_DEL,
     .group = DF_T_OPTIONS_CONFIRMATIONS_TITLE,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.confirm_deletions),
     .size = sizeof(bool)},
	{.label = DF_T_OPTIONS_CONFIRM_ROTATE,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.confirm_rotations),
     .size = sizeof(bool)},
	{.label = DF_T_OPTIONS_BACKUP_COPY,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.create_originals),
     .size = sizeof(bool)},
};

static const ui_form_field encoding_fields[] = {
	{.label = DF_T_OPTIONS_JPEG_QUALITY,
     .group = DF_T_OPTIONS_SAVE_OPTIONS,
     .type = UI_TYPE_I32,
     .flags = UI_FORM_SLIDER,
     .at = (uint32_t)offsetof(opt_form_data, settings.jpeg_save_quality),
     .size = sizeof(int32_t),
     .min = 1.0,
     .max = 100.0,
     .step = 1.0},
	{.label = DF_T_OPTIONS_WEBP_QUALITY,
     .type = UI_TYPE_I32,
     .flags = UI_FORM_SLIDER,
     .at = (uint32_t)offsetof(opt_form_data, settings.webp_quality),
     .size = sizeof(int32_t),
     .min = 1.0,
     .max = 100.0,
     .step = 1.0},
	{.label = DF_T_LOSSLESS_COMPRESSION,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.webp_lossless),
     .size = sizeof(bool)},
	{.label = DF_T_OPTIONS_JXL_QUALITY,
     .type = UI_TYPE_I32,
     .flags = UI_FORM_SLIDER,
     .at = (uint32_t)offsetof(opt_form_data, settings.jxl_quality),
     .size = sizeof(int32_t),
     .min = 1.0,
     .max = 100.0,
     .step = 1.0},
	{.label = DF_T_LOSSLESS_COMPRESSION,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.jxl_lossless),
     .size = sizeof(bool)},
	{.label = DF_T_OPTIONS_AVIF_QUALITY,
     .type = UI_TYPE_I32,
     .flags = UI_FORM_SLIDER,
     .at = (uint32_t)offsetof(opt_form_data, settings.avif_quality),
     .size = sizeof(int32_t),
     .min = 1.0,
     .max = 100.0,
     .step = 1.0},
	{.label = DF_T_LOSSLESS_COMPRESSION,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.avif_lossless),
     .size = sizeof(bool)},
};

static const ui_form_field general_fields[] = {
	{.label = DF_T_OPTIONS_SHOW_HIDDEN,
     .group = DF_T_OPTIONS_APP_OPTIONS,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.show_hidden),
     .size = sizeof(bool)},
	{.label = DF_T_OPTIONS_REUSE_EXISTING_WINDOW,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.reuse_existing_window),
     .size = sizeof(bool)},
	{.label = DF_T_OPTIONS_SHOW_HELP_TOOLTIPS,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.show_help_tooltips),
     .size = sizeof(bool)},
};

static const ui_form_field updates_fields[] = {
	{.label = DF_T_OPTIONS_CHECK_FOR_UPDATE,
     .group = DF_T_UPDATE_TITLE,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.check_for_updates),
     .size = sizeof(bool)},
	{.label = DF_T_OPTIONS_SEND_CRASH_REPORTS,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.send_crash_dumps),
     .size = sizeof(bool)},
};

static const ui_form_field advanced_fields[] = {
	{.label = DF_T_OPTIONS_USE_GPU,
     .group = DF_T_OPTIONS_ADVANCED,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.use_gpu),
     .size = sizeof(bool)},
	{.label = DF_T_OPTIONS_USE_GPU_VIDEO,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.use_d3d11va),
     .size = sizeof(bool)},
	{.label = DF_T_OPTIONS_SHOW_DEBUG_INFO,
     .type = UI_TYPE_BOOL,
     .at = (uint32_t)offsetof(opt_form_data, settings.show_debug_info),
     .size = sizeof(bool)},
};

/* ---- View definition ----------------------------------------------------------------------------------------- */

#define OPT_CARDS(n) {.kind = UI_ROW, .children = (n), .gap = OPT_CARD_GAP, .flags = UI_WRAP}
#define OPT_STACK(n, minimum, weight)                                                                                  \
	{.kind = UI_COLUMN,                                                                                                \
	 .children = (n),                                                                                                  \
	 .gap = DF_GAP_GROUP,                                                                                              \
	 .min_width = (minimum),                                                                                           \
	 .grow = (weight),                                                                                                 \
	 .align = UI_ALIGN_START}
#define OPT_FORM_CARD(slot, control_id)                                                                                \
	{.kind = UI_COLUMN,                                                                                                \
	 .children = 1,                                                                                                    \
	 .pad = 8,                                                                                                         \
	 .flags = UI_PANEL,                                                                                                \
	 .state = (uint32_t)offsetof(df_view_options_state, cards[slot].panel)},                                           \
	{                                                                                                                  \
		.kind = UI_FORM, .id = (control_id), .gap = DF_GAP_CONTROL,                                                    \
		.state = (uint32_t)offsetof(df_view_options_state, cards[slot].form),                                          \
		.buffer = (uint32_t)offsetof(df_view_options_state, cards[slot].buffer),                                       \
		.capacity = sizeof(((df_view_options_state*)0)->cards[slot].buffer)                                            \
	}

static const ui_def options_def[] = {
	{.kind = UI_SCROLL,
     .id = OPT_ID_SCROLL,
     .grow = 1,
     .pad = OPT_VIEW_PAD,
     .state = offsetof(df_view_options_state, scroll),
     .children = 1},
	{.kind = UI_COLUMN, .children = 1},
	{.kind = UI_COLUMN, .children = 10, .gap = DF_GAP_GROUP, .max_width = OPT_PAGE_WIDTH, .align = UI_ALIGN_CENTRE},

	/* 1. Your collection */
	{.kind = UI_COLUMN,
     .children = 2,
     .gap = DF_GAP_CONTROL,
     .pad = 8,
     .flags = UI_PANEL,
     .state = offsetof(df_view_options_state, col_header)},
	{.kind = UI_ROW, .children = 2, .gap = 8},
	{.kind = UI_CANVAS,
     .id = OPT_ID_COL_HEADER_ICON,
     .width = 36,
     .height = 36,
     .icon = DF_ICON_SET,
     .state = offsetof(df_view_options_state, col_icon)},
	{.kind = UI_LABEL,
     .id = OPT_ID_COL_HEADER_TITLE,
     .grow = 1,
     .style = UI_TEXT_HEADING,
     .flags = UI_WRAP,
     .label = DF_T_COLLECTION_TITLE,
     .state = offsetof(df_view_options_state, col_title)},
	{.kind = UI_LABEL,
     .id = OPT_ID_COL_HEADER_DESC,
     .label = DF_T_COLLECTION_OPTIONS_INFO,
     .flags = UI_WRAP | UI_TOOLTIP,
     .state = offsetof(df_view_options_state, col_desc)},

	OPT_CARDS(2),
	OPT_STACK(3, 320, 1),
	{.kind = UI_COLUMN,
     .children = 9,
     .gap = DF_GAP_CONTROL,
     .pad = 8,
     .flags = UI_PANEL,
     .state = offsetof(df_view_options_state, local_card)},
	{.kind = UI_LABEL,
     .label = DF_T_COLLECTION_OPTIONS_LOCAL_FOLDERS_TITLE,
     .flags = UI_WRAP,
     .style = UI_TEXT_HEADING,
     .state = offsetof(df_view_options_state, local_title)},
	{.kind = UI_BUTTON,
     .id = OPT_ID_COL_INFO_LINK,
     .style = UI_BUTTON_LINK,
     .label = DF_T_MORE_COLLECTION_OPTIONS_INFORMATION,
     .state = offsetof(df_view_options_state, col_link)},
	{.kind = UI_CHECK,
     .id = OPT_ID_COL_LOCAL_PICTURES,
     .state = offsetof(df_view_options_state, chk_pictures),
     .buffer = offsetof(df_view_options_state, chk_pictures_buf),
     .capacity = sizeof(((df_view_options_state*)0)->chk_pictures_buf)},
	{.kind = UI_CHECK,
     .id = OPT_ID_COL_LOCAL_VIDEO,
     .state = offsetof(df_view_options_state, chk_video),
     .buffer = offsetof(df_view_options_state, chk_video_buf),
     .capacity = sizeof(((df_view_options_state*)0)->chk_video_buf)},
	{.kind = UI_CHECK,
     .id = OPT_ID_COL_LOCAL_MUSIC,
     .state = offsetof(df_view_options_state, chk_music),
     .buffer = offsetof(df_view_options_state, chk_music_buf),
     .capacity = sizeof(((df_view_options_state*)0)->chk_music_buf)},
	{.kind = UI_CHECK,
     .id = OPT_ID_COL_LOCAL_OD_PICTURES,
     .state = offsetof(df_view_options_state, chk_od_pictures),
     .buffer = offsetof(df_view_options_state, chk_od_pictures_buf),
     .capacity = sizeof(((df_view_options_state*)0)->chk_od_pictures_buf)},
	{.kind = UI_CHECK,
     .id = OPT_ID_COL_LOCAL_OD_VIDEO,
     .state = offsetof(df_view_options_state, chk_od_video),
     .buffer = offsetof(df_view_options_state, chk_od_video_buf),
     .capacity = sizeof(((df_view_options_state*)0)->chk_od_video_buf)},
	{.kind = UI_CHECK,
     .id = OPT_ID_COL_LOCAL_OD_MUSIC,
     .state = offsetof(df_view_options_state, chk_od_music),
     .buffer = offsetof(df_view_options_state, chk_od_music_buf),
     .capacity = sizeof(((df_view_options_state*)0)->chk_od_music_buf)},
	{.kind = UI_CHECK,
     .id = OPT_ID_COL_LOCAL_DROPBOX,
     .state = offsetof(df_view_options_state, chk_dropbox),
     .buffer = offsetof(df_view_options_state, chk_dropbox_buf),
     .capacity = sizeof(((df_view_options_state*)0)->chk_dropbox_buf)},
	{.kind = UI_COLUMN,
     .children = 5,
     .gap = DF_GAP_CONTROL,
     .pad = 8,
     .flags = UI_PANEL,
     .state = offsetof(df_view_options_state, faces_card)},
	{.kind = UI_LABEL,
     .id = OPT_ID_FACES_TITLE,
     .style = UI_TEXT_HEADING,
     .label = DF_T_COMMAND_FACES,
     .flags = UI_WRAP,
     .state = offsetof(df_view_options_state, faces_title)},
	{.kind = UI_CHECK,
     .id = OPT_ID_FACES_PHOTOS,
     .label = DF_T_FACE_SCAN_PHOTOS,
     .state = offsetof(df_view_options_state, faces_photos)},
	{.kind = UI_CHECK,
     .id = OPT_ID_FACES_VIDEOS,
     .label = DF_T_FACE_SCAN_VIDEOS,
     .state = offsetof(df_view_options_state, faces_videos)},
	{.kind = UI_LABEL,
     .id = OPT_ID_FACES_LOCAL,
     .label = DF_T_FACE_SEARCH_LOCAL,
     .flags = UI_WRAP,
     .state = offsetof(df_view_options_state, faces_local)},
	{.kind = UI_ROW, .children = 2, .gap = 6},
	{.kind = UI_ICON,
     .width = 24,
     .height = 24,
     .icon = DF_ICON_DEL,
     .state = offsetof(df_view_options_state, faces_delete_icon)},
	{.kind = UI_BUTTON,
     .id = OPT_ID_FACES_DELETE,
     .grow = 1,
     .label = DF_T_FACE_SEARCH_DELETE,
     .state = offsetof(df_view_options_state, faces_delete)},

	{.kind = UI_COLUMN,
     .children = 4,
     .gap = DF_GAP_CONTROL,
     .pad = 8,
     .flags = UI_PANEL,
     .state = offsetof(df_view_options_state, maint_card)},
	{.kind = UI_LABEL,
     .id = OPT_ID_MAINT_TITLE,
     .style = UI_TEXT_HEADING,
     .label = DF_T_INDEX_MAINTENANCE_TITLE,
     .flags = UI_WRAP,
     .state = offsetof(df_view_options_state, maint_title)},
	{.kind = UI_LABEL,
     .id = OPT_ID_MAINT_TEXT,
     .flags = UI_WRAP,
     .state = offsetof(df_view_options_state, maint_text),
     .buffer = offsetof(df_view_options_state, maint_buf),
     .capacity = sizeof(((df_view_options_state*)0)->maint_buf)},
	{.kind = UI_LABEL,
     .id = OPT_ID_MAINT_HELP,
     .label = DF_T_INDEX_MAINTENANCE_HELP,
     .flags = UI_WRAP,
     .state = offsetof(df_view_options_state, maint_help)},
	{.kind = UI_BUTTON,
     .id = OPT_ID_MAINT_COMPACT,
     .label = DF_T_DEFRAGMENT_AND_COMPACT,
     .state = offsetof(df_view_options_state, maint_compact)},

	OPT_STACK(2, 410, 2),
	{.kind = UI_COLUMN,
     .children = 6,
     .gap = DF_GAP_CONTROL,
     .pad = 8,
     .flags = UI_PANEL,
     .state = offsetof(df_view_options_state, custom_card)},
	{.kind = UI_LABEL,
     .label = DF_T_COLLECTION_OPTIONS_CUSTOM_FOLDERS_TITLE,
     .flags = UI_WRAP,
     .style = UI_TEXT_HEADING,
     .state = offsetof(df_view_options_state, custom_title)},
	{.kind = UI_LABEL,
     .id = OPT_ID_COL_MORE_LABEL,
     .label = DF_T_COLLECTION_OPTIONS_MORE_FOLDERS,
     .flags = UI_WRAP,
     .state = offsetof(df_view_options_state, more_label)},
	{.kind = UI_EDIT,
     .id = OPT_ID_COL_MORE_EDIT,
     .style = UI_EDIT_MULTILINE,
     .label = DF_T_COLLECTION_OPTIONS_CUSTOM_FOLDERS_TITLE,
     .min_height = 224,
     .state = offsetof(df_view_options_state, more_edit),
     .buffer = offsetof(df_view_options_state, more_buf),
     .capacity = sizeof(((df_view_options_state*)0)->more_buf),
     .extra = offsetof(df_view_options_state, more_undo),
     .extra_capacity = sizeof(((df_view_options_state*)0)->more_undo)},
	{.kind = UI_BUTTON,
     .id = OPT_ID_COL_ADD_FOLDER,
     .label = DF_T_ADD_FOLDER,
     .state = offsetof(df_view_options_state, add_folder)},
	{.kind = UI_LABEL,
     .label = DF_T_COLLECTION_OPTIONS_CUSTOM_LOCATIONS_HELP,
     .flags = UI_WRAP,
     .state = offsetof(df_view_options_state, locations_help)},
	{.kind = UI_LABEL,
     .label = DF_T_COLLECTION_OPTIONS_CUSTOM_FOLDERS_HELP,
     .flags = UI_WRAP,
     .state = offsetof(df_view_options_state, exclusions_help)},
	{.kind = UI_COLUMN,
     .children = 6,
     .gap = DF_GAP_CONTROL,
     .pad = 8,
     .flags = UI_PANEL,
     .state = offsetof(df_view_options_state, library_card)},
	{.kind = UI_LABEL,
     .id = OPT_ID_COL_FOLDERS_TITLE,
     .style = UI_TEXT_HEADING,
     .label = DF_T_OPTIONS_LIBRARY_TYPES_TITLE,
     .flags = UI_WRAP,
     .state = offsetof(df_view_options_state, folders_title)},
	{.kind = UI_LABEL,
     .id = OPT_ID_COL_FOLDERS_HELP,
     .label = DF_T_OPTIONS_LIBRARY_TYPES_HELP,
     .flags = UI_WRAP,
     .state = offsetof(df_view_options_state, folders_help)},
	{.kind = UI_LABEL,
     .id = OPT_ID_COL_FOLDERS_EMPTY,
     .label = DF_T_OPTIONS_LIBRARY_TYPES_CHOOSE,
     .flags = UI_WRAP,
     .state = offsetof(df_view_options_state, folders_empty)},
	{.kind = UI_REPEAT,
     .id = OPT_ID_COL_FOLDERS_REPEAT,
     .style = UI_REPEAT_COLUMN,
     .gap = DF_GAP_CONTROL,
     .children = 1,
     .state = offsetof(df_view_options_state, folders_repeat),
     .extra = offsetof(df_view_options_state, folder_rows),
     .extra_capacity = sizeof(((df_view_options_state*)0)->folder_rows),
     .stride = sizeof(opt_folder_row)},
	{.kind = UI_COLUMN,
     .id = OPT_ID_COL_FOLDER_ROW,
     .children = 2,
     .gap = DF_GAP_COMPACT,
     .state = offsetof(df_view_options_state, folder_rows) + offsetof(opt_folder_row, group)},
	{.kind = UI_LABEL,
     .id = OPT_ID_COL_FOLDER_PATH,
     .flags = UI_WRAP | UI_TOOLTIP,
     .state = offsetof(df_view_options_state, folder_rows) + offsetof(opt_folder_row, path_label),
     .buffer = offsetof(df_view_options_state, folder_rows) + offsetof(opt_folder_row, path_text),
     .capacity = sizeof(((opt_folder_row*)0)->path_text)},
	{.kind = UI_ROW, .children = 2, .gap = 8, .flags = UI_WRAP, .align = UI_JUSTIFY_BETWEEN},
	{.kind = UI_DROPDOWN,
     .id = OPT_ID_COL_FOLDER_KIND,
     .label = DF_T_OPTIONS_LIBRARY_TYPES_TITLE,
     .width = 160,
     .children = 4,
     .state = offsetof(df_view_options_state, folder_rows) + offsetof(opt_folder_row, kind_dropdown)},
	{.kind = UI_LABEL, .id = OPT_KIND_FIRST + DF_LIBRARY_KIND_AUTOMATIC, .label = DF_T_LIBRARY_KIND_AUTOMATIC},
	{.kind = UI_LABEL, .id = OPT_KIND_FIRST + DF_LIBRARY_KIND_PERSONAL, .label = DF_T_LIBRARY_KIND_PERSONAL},
	{.kind = UI_LABEL, .id = OPT_KIND_FIRST + DF_LIBRARY_KIND_FILMS_TV, .label = DF_T_LIBRARY_KIND_FILMS_TV},
	{.kind = UI_LABEL, .id = OPT_KIND_FIRST + DF_LIBRARY_KIND_MUSIC, .label = DF_T_LIBRARY_KIND_MUSIC},
	{.kind = UI_CHECK,
     .id = OPT_ID_COL_FOLDER_CHECK,
     .label = DF_T_OPTIONS_SUBFOLDERS_CHECK,
     .flags = UI_TOOLTIP,
     .state = offsetof(df_view_options_state, folder_rows) + offsetof(opt_folder_row, subfolders_check)},
	{.kind = UI_CHECK,
     .id = OPT_ID_COL_READ_NFO,
     .label = DF_T_OPTIONS_READ_NFO_CHECK,
     .flags = UI_TOOLTIP,
     .state = offsetof(df_view_options_state, chk_read_nfo)},
	{.kind = UI_LABEL,
     .id = OPT_ID_COL_NFO_HELP,
     .label = DF_T_OPTIONS_READ_NFO,
     .flags = UI_WRAP,
     .state = offsetof(df_view_options_state, nfo_help)},

	/* 2. Viewing and playback */
	{.kind = UI_COLUMN,
     .children = 2,
     .gap = DF_GAP_CONTROL,
     .pad = 8,
     .flags = UI_PANEL,
     .state = offsetof(df_view_options_state, view_header)},
	{.kind = UI_ROW, .children = 2, .gap = 8},
	{.kind = UI_CANVAS,
     .id = OPT_ID_VIEW_HEADER_ICON,
     .width = 36,
     .height = 36,
     .icon = DF_ICON_PREVIEW,
     .state = offsetof(df_view_options_state, view_icon)},
	{.kind = UI_LABEL,
     .id = OPT_ID_VIEW_HEADER_TITLE,
     .grow = 1,
     .style = UI_TEXT_HEADING,
     .flags = UI_WRAP,
     .label = DF_T_OPTIONS_SECTION_VIEWING,
     .state = offsetof(df_view_options_state, view_title)},
	{.kind = UI_LABEL,
     .id = OPT_ID_VIEW_HEADER_DESC,
     .label = DF_T_OPTIONS_SECTION_VIEWING_INFO,
     .flags = UI_WRAP,
     .state = offsetof(df_view_options_state, view_desc)},
	OPT_CARDS(2),
	OPT_STACK(2, 320, 1),
	OPT_FORM_CARD(OPT_VIEWING, OPT_ID_FORM_VIEWING),
	OPT_FORM_CARD(OPT_SORT, OPT_ID_FORM_SORT),
	OPT_STACK(2, 410, 2),
	OPT_FORM_CARD(OPT_PLAYBACK, OPT_ID_FORM_PLAYBACK),
	{.kind = UI_COLUMN,
     .children = 3,
     .gap = DF_GAP_CONTROL,
     .pad = 8,
     .flags = UI_PANEL,
     .state = (uint32_t)offsetof(df_view_options_state, cards[OPT_ON_THIS_DAY].panel)},
	{.kind = UI_LABEL,
     .label = DF_T_OPTIONS_ON_THIS_DAY_TITLE,
     .style = UI_TEXT_HEADING,
     .flags = UI_WRAP,
     .state = offsetof(df_view_options_state, day_title)},
	{.kind = UI_LABEL,
     .label = DF_T_OPTIONS_ON_THIS_DAY_HELP,
     .flags = UI_WRAP,
     .state = offsetof(df_view_options_state, day_help)},
	{.kind = UI_FORM,
     .id = OPT_ID_FORM_ON_THIS_DAY,
     .gap = DF_GAP_CONTROL,
     .state = (uint32_t)offsetof(df_view_options_state, cards[OPT_ON_THIS_DAY].form),
     .buffer = (uint32_t)offsetof(df_view_options_state, cards[OPT_ON_THIS_DAY].buffer),
     .capacity = sizeof(((df_view_options_state*)0)->cards[OPT_ON_THIS_DAY].buffer)},

	/* 3. Sidebar */
	{.kind = UI_COLUMN,
     .id = OPT_ID_SIDEBAR_HEADER,
     .children = 2,
     .gap = DF_GAP_CONTROL,
     .pad = 8,
     .flags = UI_PANEL,
     .state = offsetof(df_view_options_state, sidebar_header)},
	{.kind = UI_ROW, .children = 2, .gap = 8},
	{.kind = UI_CANVAS,
     .id = OPT_ID_SIDEBAR_HEADER_ICON,
     .width = 36,
     .height = 36,
     .icon = DF_ICON_NAVIGATION,
     .state = offsetof(df_view_options_state, sidebar_icon)},
	{.kind = UI_LABEL,
     .id = OPT_ID_SIDEBAR_HEADER_TITLE,
     .grow = 1,
     .style = UI_TEXT_HEADING,
     .flags = UI_WRAP,
     .label = DF_T_CUSTOMISE_SIDEBAR_TITLE,
     .state = offsetof(df_view_options_state, sidebar_title)},
	{.kind = UI_LABEL,
     .id = OPT_ID_SIDEBAR_HEADER_DESC,
     .label = DF_T_CUSTOMISE_SIDEBAR_DESC,
     .flags = UI_WRAP,
     .state = offsetof(df_view_options_state, sidebar_desc)},
	OPT_CARDS(2),
	OPT_STACK(2, 320, 1),
	OPT_FORM_CARD(OPT_SIDEBAR, OPT_ID_FORM_SIDEBAR),
	{.kind = UI_COLUMN,
     .children = 5,
     .gap = DF_GAP_CONTROL,
     .pad = 8,
     .flags = UI_PANEL,
     .state = offsetof(df_view_options_state, tags.panel)},
	{.kind = UI_LABEL,
     .label = DF_T_CUSTOMISE_TAGS_TITLE,
     .style = UI_TEXT_HEADING,
     .flags = UI_WRAP,
     .state = offsetof(df_view_options_state, tags.title)},
	{.kind = UI_LABEL,
     .label = DF_T_CUSTOMISE_TAGS_HELP,
     .flags = UI_WRAP,
     .state = offsetof(df_view_options_state, tags.help)},
	{.kind = UI_LABEL, .label = DF_T_HELP_TAG1, .flags = UI_WRAP, .state = offsetof(df_view_options_state, tag_spaces)},
	{.kind = UI_LABEL, .label = DF_T_HELP_TAG2, .flags = UI_WRAP, .state = offsetof(df_view_options_state, tag_quotes)},
	{.kind = UI_EDIT,
     .id = OPT_ID_TAGS,
     .style = UI_EDIT_MULTILINE,
     .label = DF_T_CUSTOMISE_TAGS_TITLE,
     .min_height = 192,
     .max_height = 520,
     .state = offsetof(df_view_options_state, tags.edit),
     .buffer = offsetof(df_view_options_state, form_data.settings.favorite_tags),
     .capacity = sizeof(((df_view_options_state*)0)->form_data.settings.favorite_tags),
     .extra = offsetof(df_view_options_state, tags.undo),
     .extra_capacity = sizeof(((df_view_options_state*)0)->tags.undo)},

	{.kind = UI_COLUMN,
     .children = 3,
     .min_width = 410,
     .grow = 2,
     .align = UI_ALIGN_STRETCH,
     .gap = DF_GAP_CONTROL,
     .pad = 8,
     .flags = UI_PANEL,
     .state = offsetof(df_view_options_state, searches.panel)},
	{.kind = UI_LABEL,
     .label = DF_T_CUSTOMISE_SEARCHES_TITLE,
     .style = UI_TEXT_HEADING,
     .flags = UI_WRAP,
     .state = offsetof(df_view_options_state, searches.title)},
	{.kind = UI_LABEL,
     .label = DF_T_CUSTOMIZE_SEARCHES_HELP,
     .flags = UI_WRAP,
     .state = offsetof(df_view_options_state, searches.help)},
	{.kind = UI_EDIT,
     .id = OPT_ID_SEARCHES,
     .style = UI_EDIT_MULTILINE,
     .label = DF_T_CUSTOMISE_SEARCHES_TITLE,
     .grow = 1,
     .min_height = 264,
     .state = offsetof(df_view_options_state, searches.edit),
     .buffer = offsetof(df_view_options_state, form_data.favorite_searches),
     .capacity = sizeof(((df_view_options_state*)0)->form_data.favorite_searches),
     .extra = offsetof(df_view_options_state, searches.undo),
     .extra_capacity = sizeof(((df_view_options_state*)0)->searches.undo)},

	/* 4. Editing and saving */
	{.kind = UI_COLUMN,
     .children = 2,
     .gap = DF_GAP_CONTROL,
     .pad = 8,
     .flags = UI_PANEL,
     .state = offsetof(df_view_options_state, edit_header)},
	{.kind = UI_ROW, .children = 2, .gap = 8},
	{.kind = UI_CANVAS,
     .id = OPT_ID_EDIT_HEADER_ICON,
     .width = 36,
     .height = 36,
     .icon = DF_ICON_EDIT,
     .state = offsetof(df_view_options_state, edit_icon)},
	{.kind = UI_LABEL,
     .id = OPT_ID_EDIT_HEADER_TITLE,
     .grow = 1,
     .style = UI_TEXT_HEADING,
     .flags = UI_WRAP,
     .label = DF_T_OPTIONS_SECTION_EDITING,
     .state = offsetof(df_view_options_state, edit_title)},
	{.kind = UI_LABEL,
     .id = OPT_ID_EDIT_HEADER_DESC,
     .label = DF_T_OPTIONS_SECTION_EDITING_INFO,
     .flags = UI_WRAP,
     .state = offsetof(df_view_options_state, edit_desc)},
	OPT_CARDS(2),
	OPT_STACK(1, 320, 1),
	OPT_FORM_CARD(OPT_EDITING, OPT_ID_FORM_EDITING),
	OPT_STACK(1, 410, 2),
	OPT_FORM_CARD(OPT_ENCODING, OPT_ID_FORM_ENCODING),

	/* 5. General */
	{.kind = UI_COLUMN,
     .children = 2,
     .gap = DF_GAP_CONTROL,
     .pad = 8,
     .flags = UI_PANEL,
     .state = offsetof(df_view_options_state, gen_header)},
	{.kind = UI_ROW, .children = 2, .gap = 8},
	{.kind = UI_CANVAS,
     .id = OPT_ID_GEN_HEADER_ICON,
     .width = 36,
     .height = 36,
     .icon = DF_ICON_SETTINGS,
     .state = offsetof(df_view_options_state, gen_icon)},
	{.kind = UI_LABEL,
     .id = OPT_ID_GEN_HEADER_TITLE,
     .grow = 1,
     .style = UI_TEXT_HEADING,
     .flags = UI_WRAP,
     .label = DF_T_OPTIONS_SECTION_GENERAL,
     .state = offsetof(df_view_options_state, gen_title)},
	{.kind = UI_LABEL,
     .id = OPT_ID_GEN_HEADER_DESC,
     .label = DF_T_OPTIONS_SECTION_GENERAL_INFO,
     .flags = UI_WRAP,
     .state = offsetof(df_view_options_state, gen_desc)},
	OPT_CARDS(3),
	OPT_STACK(1, 350, 1),
	OPT_FORM_CARD(OPT_GENERAL, OPT_ID_FORM_GENERAL),
	OPT_STACK(1, 350, 1),
	OPT_FORM_CARD(OPT_UPDATES, OPT_ID_FORM_UPDATES),
	OPT_STACK(1, 350, 1),
	OPT_FORM_CARD(OPT_ADVANCED, OPT_ID_FORM_ADVANCED),
};

#undef OPT_FORM_CARD
#undef OPT_CARDS
#undef OPT_STACK

static df_view_options_state state = {
	.view = {.def = options_def,
             .count = (uint32_t)(sizeof options_def / sizeof options_def[0]),
             .size = (uint32_t)sizeof(df_view_options_state),
             .name = DD_STR("options")},
	.faces_delete_icon = {.color = UINT32_C(0xFF0069BB)},
};

static ui_form encoding_form(void)
{
	memcpy(state.encoding_fields, encoding_fields, sizeof encoding_fields);
	const bool lossless[] = {
		state.form_data.settings.webp_lossless,
		state.form_data.settings.jxl_lossless,
		state.form_data.settings.avif_lossless,
	};
	const size_t quality_index[] = {1, 3, 5};
	for (size_t i = 0; i < sizeof lossless / sizeof lossless[0]; ++i)
	{
		ui_form_field* const field = &state.encoding_fields[quality_index[i]];
		if (lossless[i])
		{
			field->flags |= UI_FORM_DISABLED;
		}
		else
		{
			field->flags &= (uint16_t)~(uint16_t)UI_FORM_DISABLED;
		}
	}
	return (ui_form){.fields = state.encoding_fields,
	                 .field_count = (uint32_t)(sizeof encoding_fields / sizeof encoding_fields[0]),
	                 .generation = state.form_gen,
	                 .data = dd_slice_of(&state.form_data, sizeof state.form_data)};
}

/* ---- Folder & screen helpers --------------------------------------------------------------------------------- */

static void add_unique_folder_str(df_array* out, dd_string folder)
{
	if (folder.len == 0)
	{
		return;
	}
	const dd_string* items = (const dd_string*)out->p;
	for (size_t i = 0; i < out->count; ++i)
	{
		if (txt_icmp(items[i], folder) == 0)
		{
			return;
		}
	}
	dd_string* slot = (dd_string*)df_array_push(out);
	if (slot != NULL)
	{
		*slot = df_intern(folder);
	}
}

static void split_lines_to_stored(dd_string text, dd_slice_u8 out, char sep)
{
	if (out.len == 0)
	{
		return;
	}
	out.p[0] = '\0';
	size_t pos = 0;
	bool first = true;

	while (pos < text.len)
	{
		size_t end = pos;
		while (end < text.len && text.p[end] != '\n' && text.p[end] != '\r')
		{
			++end;
		}
		dd_string line = txt_str_trim((dd_string){text.p + pos, end - pos});
		if (line.len > 0)
		{
			if (!first)
			{
				if (sep == '\r')
				{
					df_text_append(out, df_cs("\r\n"));
				}
				else
				{
					df_text_append(out, df_cs("\n"));
				}
			}
			df_text_append(out, line);
			first = false;
		}
		pos = end;
		while (pos < text.len && (text.p[pos] == '\n' || text.p[pos] == '\r'))
		{
			++pos;
		}
	}
}

static bool path_is_absolute(dd_string path)
{
	if (path.len == 0)
	{
		return false;
	}
	if (sys_environment_facts_now().family == SYS_FAMILY_WINDOWS)
	{
		if (path.len >= 3 && ((path.p[0] >= 'A' && path.p[0] <= 'Z') || (path.p[0] >= 'a' && path.p[0] <= 'z')) &&
		    path.p[1] == ':' && (path.p[2] == '\\' || path.p[2] == '/'))
		{
			return true;
		}
		if (path.len >= 2 && ((path.p[0] == '\\' && path.p[1] == '\\') || (path.p[0] == '/' && path.p[1] == '/')))
		{
			return true;
		}
		return false;
	}
	return path.p[0] == '/';
}

dd_status df_collection_root_folders(const df_settings_index* collection, const df_options_local_folders* local,
                                     df_array* out_folders)
{
	if (collection == NULL || out_folders == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (local != NULL)
	{
		if (collection->pictures)
		{
			add_unique_folder_str(out_folders, local->pictures);
		}
		if (collection->video)
		{
			add_unique_folder_str(out_folders, local->video);
		}
		if (collection->music)
		{
			add_unique_folder_str(out_folders, local->music);
		}
		if (collection->drop_box)
		{
			add_unique_folder_str(out_folders, local->dropbox_photos);
		}
		if (collection->onedrive_pictures)
		{
			add_unique_folder_str(out_folders, local->onedrive_pictures);
		}
		if (collection->onedrive_video)
		{
			add_unique_folder_str(out_folders, local->onedrive_video);
		}
		if (collection->onedrive_music)
		{
			add_unique_folder_str(out_folders, local->onedrive_music);
		}
	}

	const dd_string more = dd_string_cstr(collection->more_folders);
	size_t pos = 0;
	while (pos < more.len)
	{
		size_t end = pos;
		while (end < more.len && more.p[end] != '\n' && more.p[end] != '\r')
		{
			++end;
		}
		const dd_string line = txt_str_trim((dd_string){more.p + pos, end - pos});
		if (line.len > 0 && line.p[0] != '-' && path_is_absolute(line))
		{
			add_unique_folder_str(out_folders, line);
		}
		pos = end;
		while (pos < more.len && (more.p[pos] == '\n' || more.p[pos] == '\r'))
		{
			++pos;
		}
	}

	return DD_OK;
}

typedef struct opt_parsed_lib_type
{
	dd_string folder;
	df_library_kind kind;
} opt_parsed_lib_type;

static df_library_kind parse_library_kind_token(dd_string tok)
{
	if (df_text_ieq(tok, df_cs("personal")))
	{
		return DF_LIBRARY_KIND_PERSONAL;
	}
	if (df_text_ieq(tok, df_cs("films_tv")))
	{
		return DF_LIBRARY_KIND_FILMS_TV;
	}
	if (df_text_ieq(tok, df_cs("music")))
	{
		return DF_LIBRARY_KIND_MUSIC;
	}
	return DF_LIBRARY_KIND_AUTOMATIC;
}

static dd_string library_kind_token(df_library_kind k)
{
	switch (k)
	{
	case DF_LIBRARY_KIND_PERSONAL: return df_cs("personal");
	case DF_LIBRARY_KIND_FILMS_TV: return df_cs("films_tv");
	case DF_LIBRARY_KIND_MUSIC: return df_cs("music");
	case DF_LIBRARY_KIND_AUTOMATIC: return df_cs("automatic");
	}
	return df_cs("automatic");
}

static void parse_library_types_str(dd_string text, df_array* out_types)
{
	size_t pos = 0;
	while (pos < text.len)
	{
		size_t end = pos;
		while (end < text.len && text.p[end] != '\n' && text.p[end] != '\r')
		{
			++end;
		}
		const dd_string line = txt_str_trim((dd_string){text.p + pos, end - pos});
		size_t tab = 0;
		while (tab < line.len && line.p[tab] != '\t')
		{
			++tab;
		}
		if (tab < line.len)
		{
			const dd_string tok = txt_str_trim((dd_string){line.p, tab});
			const dd_string folder = txt_str_trim((dd_string){line.p + tab + 1, line.len - tab - 1});
			if (folder.len > 0)
			{
				opt_parsed_lib_type* p = (opt_parsed_lib_type*)df_array_push(out_types);
				if (p != NULL)
				{
					p->folder = df_intern(folder);
					p->kind = parse_library_kind_token(tok);
				}
			}
		}
		pos = end;
		while (pos < text.len && (text.p[pos] == '\n' || text.p[pos] == '\r'))
		{
			++pos;
		}
	}
}

dd_status df_library_type_folders(const df_settings_index* collection, const df_options_local_folders* local,
                                  df_array* out_folders)
{
	const dd_status st = df_collection_root_folders(collection, local, out_folders);
	if (st != DD_OK)
	{
		return st;
	}
	df_array types;
	df_array_init(&types, sizeof(opt_parsed_lib_type));
	parse_library_types_str(dd_string_cstr(collection->library_types), &types);
	const opt_parsed_lib_type* items = (const opt_parsed_lib_type*)types.p;
	for (size_t i = 0; i < types.count; ++i)
	{
		add_unique_folder_str(out_folders, items[i].folder);
	}
	df_array_free(&types);
	return DD_OK;
}

static int32_t cmp_monitor_ptr(void* ctx, const void* a_ptr, const void* b_ptr)
{
	(void)ctx;
	const pf_monitor* a = *(const pf_monitor* const*)a_ptr;
	const pf_monitor* b = *(const pf_monitor* const*)b_ptr;
	if (a->bounds.left != b->bounds.left)
	{
		return a->bounds.left < b->bounds.left ? -1 : 1;
	}
	if (a->bounds.top != b->bounds.top)
	{
		return a->bounds.top < b->bounds.top ? -1 : 1;
	}
	return 0;
}

dd_status df_screen_choices(pf_monitor_slice all, df_array* out_choices)
{
	if (out_choices == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (all.len == 0 || all.p == NULL)
	{
		return DD_OK;
	}

	df_array ptrs;
	df_array_init(&ptrs, sizeof(const pf_monitor*));
	for (size_t i = 0; i < all.len; ++i)
	{
		const pf_monitor** slot = (const pf_monitor**)df_array_push(&ptrs);
		if (slot == NULL)
		{
			df_array_free(&ptrs);
			return DD_NO_MEMORY;
		}
		*slot = &all.p[i];
	}
	(void)df_array_sort(&ptrs, cmp_monitor_ptr, NULL);

	const pf_monitor* const* sorted = (const pf_monitor* const*)ptrs.p;
	for (size_t i = 0; i < ptrs.count; ++i)
	{
		char base_name[128];
		if (sorted[i]->name[0] != '\0')
		{
			df_text_copy(dd_slice_of(base_name, sizeof base_name), dd_string_cstr(sorted[i]->name));
		}
		else
		{
			const ld_size sz = {sorted[i]->bounds.right - sorted[i]->bounds.left,
			                    sorted[i]->bounds.bottom - sorted[i]->bounds.top};
			const dd_string dim = df_format_dimensions(sz, dd_slice_of(base_name, sizeof base_name));
			if (dim.len < sizeof base_name)
			{
				base_name[dim.len] = '\0';
			}
		}

		size_t same = 0;
		size_t number = 0;
		for (size_t j = 0; j < ptrs.count; ++j)
		{
			char other_name[128];
			if (sorted[j]->name[0] != '\0')
			{
				df_text_copy(dd_slice_of(other_name, sizeof other_name), dd_string_cstr(sorted[j]->name));
			}
			else
			{
				const ld_size sz = {sorted[j]->bounds.right - sorted[j]->bounds.left,
				                    sorted[j]->bounds.bottom - sorted[j]->bounds.top};
				const dd_string dim = df_format_dimensions(sz, dd_slice_of(other_name, sizeof other_name));
				if (dim.len < sizeof other_name)
				{
					other_name[dim.len] = '\0';
				}
			}
			if (strcmp(base_name, other_name) == 0)
			{
				++same;
				if (j <= i)
				{
					++number;
				}
			}
		}

		df_options_screen_choice* ch = (df_options_screen_choice*)df_array_push(out_choices);
		if (ch == NULL)
		{
			df_array_free(&ptrs);
			return DD_NO_MEMORY;
		}
		df_text_copy(dd_slice_of(ch->id, sizeof ch->id), dd_string_cstr(sorted[i]->id));
		const dd_slice_u8 name = dd_slice_of(ch->name, sizeof ch->name);
		(void)df_text_copy(name, dd_string_cstr(base_name));
		if (same > 1)
		{
			char suffix[32];
			(void)snprintf(suffix, sizeof suffix, " (%zu)", number);
			(void)df_text_append(name, df_cs(suffix));
		}
	}

	df_array_free(&ptrs);
	return DD_OK;
}

/* ---- Apply & compare ----------------------------------------------------------------------------------------- */

static bool cstr_eq(const char* a, const char* b)
{
	return strcmp(a, b) == 0;
}

static bool favorite_searches_eq(const df_array* a, const df_array* b)
{
	if (a->count != b->count)
	{
		return false;
	}
	const df_favorite_search* pa = (const df_favorite_search*)a->p;
	const df_favorite_search* pb = (const df_favorite_search*)b->p;
	for (size_t i = 0; i < a->count; ++i)
	{
		if (pa[i].heading != pb[i].heading || !dd_string_eq(pa[i].title, pb[i].title) ||
		    !dd_string_eq(pa[i].path, pb[i].path))
		{
			return false;
		}
	}
	return true;
}

void df_apply_edited_options(const df_settings* from, df_settings* to)
{
	if (from == NULL || to == NULL)
	{
		return;
	}

	/* Viewing */
	to->show_rotated = from->show_rotated;
	to->scale_up = from->scale_up;
	to->highlight_large_items = from->highlight_large_items;
	to->sort_dates_descending = from->sort_dates_descending;
	to->sort_names_descending = from->sort_names_descending;
	to->sort_sizes_ascending = from->sort_sizes_ascending;
	to->large_font = from->large_font;
	to->show_shadow = from->show_shadow;
	to->raw_preview = from->raw_preview;
	to->verbose_metadata = from->verbose_metadata;
	to->zoom_navigator = from->zoom_navigator;
	to->stop_at_ends = from->stop_at_ends;
	df_text_copy(dd_slice_of(to->on_this_day_folders, sizeof to->on_this_day_folders),
	             dd_string_cstr(from->on_this_day_folders));
	df_text_copy(dd_slice_of(to->on_this_day_people, sizeof to->on_this_day_people),
	             dd_string_cstr(from->on_this_day_people));

	/* Application */
	to->show_hidden = from->show_hidden;
	to->reuse_existing_window = from->reuse_existing_window;
	to->confirm_deletions = from->confirm_deletions;
	to->confirm_rotations = from->confirm_rotations;
	to->show_help_tooltips = from->show_help_tooltips;
	df_text_copy(dd_slice_of(to->language, sizeof to->language), dd_string_cstr(from->language));

	/* Playback */
	to->auto_play = from->auto_play;
	to->auto_advance = from->auto_advance;
	to->last_played_pos = from->last_played_pos;
	to->repeat = from->repeat;
	df_text_copy(dd_slice_of(to->sound_device, sizeof to->sound_device), dd_string_cstr(from->sound_device));
	to->slideshow_delay = from->slideshow_delay;
	if (to->slideshow_delay < DF_MIN_SLIDESHOW_DELAY)
	{
		to->slideshow_delay = DF_MIN_SLIDESHOW_DELAY;
	}
	else if (to->slideshow_delay > DF_MAX_SLIDESHOW_DELAY)
	{
		to->slideshow_delay = DF_MAX_SLIDESHOW_DELAY;
	}
	to->seek_step = from->seek_step;
	if (to->seek_step < DF_MIN_SEEK_STEP)
	{
		to->seek_step = DF_MIN_SEEK_STEP;
	}
	else if (to->seek_step > DF_MAX_SEEK_STEP)
	{
		to->seek_step = DF_MAX_SEEK_STEP;
	}
	to->subtitles = from->subtitles;
	df_text_copy(dd_slice_of(to->subtitle_language, sizeof to->subtitle_language),
	             dd_string_cstr(from->subtitle_language));

	/* Another screen */
	df_text_copy(dd_slice_of(to->other_screen, sizeof to->other_screen), dd_string_cstr(from->other_screen));
	df_text_copy(dd_slice_of(to->other_screen_name, sizeof to->other_screen_name),
	             dd_string_cstr(from->other_screen_name));
	to->other_screen_captions = from->other_screen_captions;

	/* Collection */
	to->collection = from->collection;
	to->read_nfo = from->read_nfo;

	/* Sidebar */
	to->show_sidebar = from->show_sidebar;
	to->sidebar.show_total_items = from->sidebar.show_total_items;
	to->sidebar.show_history = from->sidebar.show_history;
	to->sidebar.show_world_map = from->sidebar.show_world_map;
	to->sidebar.show_drives = from->sidebar.show_drives;
	to->sidebar.show_favorite_searches = from->sidebar.show_favorite_searches;
	to->sidebar.show_tags = from->sidebar.show_tags;
	to->sidebar.show_ratings = from->sidebar.show_ratings;
	to->sidebar.show_labels = from->sidebar.show_labels;
	to->sidebar.show_artists = from->sidebar.show_artists;
	to->sidebar.show_albums = from->sidebar.show_albums;
	to->sidebar.show_genres = from->sidebar.show_genres;
	to->sidebar.show_shows = from->sidebar.show_shows;
	to->sidebar.show_favorite_tags_only = from->sidebar.show_favorite_tags_only;
	to->sidebar.history_start_year = from->sidebar.history_start_year;
	(void)df_array_copy(&to->favorite_searches, &from->favorite_searches);
	df_text_copy(dd_slice_of(to->favorite_tags, sizeof to->favorite_tags), dd_string_cstr(from->favorite_tags));

	/* Saving */
	to->create_originals = from->create_originals;
	to->jpeg_save_quality = from->jpeg_save_quality;
	to->webp_quality = from->webp_quality;
	to->webp_lossless = from->webp_lossless;
	to->jxl_quality = from->jxl_quality;
	to->jxl_lossless = from->jxl_lossless;
	to->avif_quality = from->avif_quality;
	to->avif_lossless = from->avif_lossless;

	/* Updates and advanced */
	if (!df_package_updates())
	{
		to->check_for_updates = from->check_for_updates;
	}
	if (!df_store_build())
	{
		to->send_crash_dumps = from->send_crash_dumps;
	}
	to->use_gpu = from->use_gpu;
	to->use_d3d11va = from->use_d3d11va;
	to->show_debug_info = from->show_debug_info;
}

bool df_edited_options_differ(const df_settings* a, const df_settings* b)
{
	if (a == NULL || b == NULL)
	{
		return a != b;
	}

	if (a->show_rotated != b->show_rotated || a->scale_up != b->scale_up ||
	    a->highlight_large_items != b->highlight_large_items || a->sort_dates_descending != b->sort_dates_descending ||
	    a->sort_names_descending != b->sort_names_descending || a->sort_sizes_ascending != b->sort_sizes_ascending ||
	    a->large_font != b->large_font || a->show_shadow != b->show_shadow || a->raw_preview != b->raw_preview ||
	    a->verbose_metadata != b->verbose_metadata || a->zoom_navigator != b->zoom_navigator ||
	    a->stop_at_ends != b->stop_at_ends || !cstr_eq(a->on_this_day_folders, b->on_this_day_folders) ||
	    !cstr_eq(a->on_this_day_people, b->on_this_day_people))
	{
		return true;
	}

	if (a->show_hidden != b->show_hidden || a->reuse_existing_window != b->reuse_existing_window ||
	    a->confirm_deletions != b->confirm_deletions || a->confirm_rotations != b->confirm_rotations ||
	    a->show_help_tooltips != b->show_help_tooltips || !cstr_eq(a->language, b->language))
	{
		return true;
	}

	if (a->auto_play != b->auto_play || a->auto_advance != b->auto_advance ||
	    a->last_played_pos != b->last_played_pos || a->repeat != b->repeat ||
	    !cstr_eq(a->sound_device, b->sound_device) || a->slideshow_delay != b->slideshow_delay ||
	    a->seek_step != b->seek_step || a->subtitles != b->subtitles ||
	    !cstr_eq(a->subtitle_language, b->subtitle_language))
	{
		return true;
	}

	if (!cstr_eq(a->other_screen, b->other_screen) || !cstr_eq(a->other_screen_name, b->other_screen_name) ||
	    a->other_screen_captions != b->other_screen_captions)
	{
		return true;
	}

	if (memcmp(&a->collection, &b->collection, sizeof(df_settings_index)) != 0 || a->read_nfo != b->read_nfo)
	{
		return true;
	}

	if (a->show_sidebar != b->show_sidebar || a->sidebar.show_total_items != b->sidebar.show_total_items ||
	    a->sidebar.show_history != b->sidebar.show_history || a->sidebar.show_world_map != b->sidebar.show_world_map ||
	    a->sidebar.show_drives != b->sidebar.show_drives ||
	    a->sidebar.show_favorite_searches != b->sidebar.show_favorite_searches ||
	    a->sidebar.show_tags != b->sidebar.show_tags || a->sidebar.show_ratings != b->sidebar.show_ratings ||
	    a->sidebar.show_labels != b->sidebar.show_labels || a->sidebar.show_artists != b->sidebar.show_artists ||
	    a->sidebar.show_albums != b->sidebar.show_albums || a->sidebar.show_genres != b->sidebar.show_genres ||
	    a->sidebar.show_shows != b->sidebar.show_shows ||
	    a->sidebar.show_favorite_tags_only != b->sidebar.show_favorite_tags_only ||
	    a->sidebar.history_start_year != b->sidebar.history_start_year ||
	    !favorite_searches_eq(&a->favorite_searches, &b->favorite_searches) ||
	    !cstr_eq(a->favorite_tags, b->favorite_tags))
	{
		return true;
	}

	if (a->create_originals != b->create_originals || a->jpeg_save_quality != b->jpeg_save_quality ||
	    a->webp_quality != b->webp_quality || a->webp_lossless != b->webp_lossless ||
	    a->jxl_quality != b->jxl_quality || a->jxl_lossless != b->jxl_lossless || a->avif_quality != b->avif_quality ||
	    a->avif_lossless != b->avif_lossless)
	{
		return true;
	}

	if (!df_package_updates() && a->check_for_updates != b->check_for_updates)
	{
		return true;
	}
	if (!df_store_build() && a->send_crash_dumps != b->send_crash_dumps)
	{
		return true;
	}
	if (a->use_gpu != b->use_gpu || a->use_d3d11va != b->use_d3d11va || a->show_debug_info != b->show_debug_info)
	{
		return true;
	}

	return false;
}

/* ---- Stored form conversion ---------------------------------------------------------------------------------- */

static void sync_controls_to_form_data(void)
{
	df_settings* s = &state.form_data.settings;
	s->collection.pictures = state.chk_pictures.value == UI_CHECK_ON;
	s->collection.video = state.chk_video.value == UI_CHECK_ON;
	s->collection.music = state.chk_music.value == UI_CHECK_ON;
	s->collection.onedrive_pictures = state.chk_od_pictures.value == UI_CHECK_ON;
	s->collection.onedrive_video = state.chk_od_video.value == UI_CHECK_ON;
	s->collection.onedrive_music = state.chk_od_music.value == UI_CHECK_ON;
	s->collection.drop_box = state.chk_dropbox.value == UI_CHECK_ON;
	s->read_nfo = state.chk_read_nfo.value == UI_CHECK_ON;
	s->faces.photos = state.faces_photos.value == UI_CHECK_ON;
	s->faces.videos = state.faces_videos.value == UI_CHECK_ON;
	split_lines_to_stored(dd_string_cstr(state.more_buf),
	                      dd_slice_of(s->collection.more_folders, sizeof s->collection.more_folders), '\n');
}

static void store_folder_rows(df_settings_index* collection)
{
	dd_slice_u8 types = dd_slice_of(collection->library_types, sizeof collection->library_types);
	dd_slice_u8 without = dd_slice_of(collection->without_subfolders, sizeof collection->without_subfolders);
	types.p[0] = '\0';
	without.p[0] = '\0';
	bool first_type = true;
	bool first_without = true;

	for (uint32_t i = 0; i < state.folders_repeat.count; ++i)
	{
		const opt_folder_row* row = &state.folder_rows[i];
		const df_library_kind kind = (df_library_kind)(row->kind_dropdown.value - OPT_KIND_FIRST);
		if (!first_type)
		{
			df_text_append(types, df_cs("\n"));
		}
		df_text_append(types, library_kind_token(kind));
		df_text_append(types, df_cs("\t"));
		df_text_append(types, row->folder);
		first_type = false;

		if (row->is_root && row->subfolders_check.value != UI_CHECK_ON)
		{
			if (!first_without)
			{
				df_text_append(without, df_cs("\n"));
			}
			df_text_append(without, row->folder);
			first_without = false;
		}
	}
}

static const char* const subtitle_codes[] = {"",   "en", "ar", "cs", "da", "de", "el", "es", "fi",
                                             "fr", "he", "hi", "hu", "it", "ja", "ko", "nl", "no",
                                             "pl", "pt", "ro", "ru", "sv", "tr", "uk", "zh"};

static void playback_choices(const df_settings* s)
{
	_Static_assert(sizeof subtitle_codes / sizeof subtitle_codes[0] < OPT_MAX_CHOICES, "Reserve an unlisted language");
	uint32_t languages = 1;
	state.subtitle_lang_choices[0] = (ui_form_choice){.label = DF_T_SUBTITLE_LANGUAGE_APP};
	for (; languages < sizeof subtitle_codes / sizeof subtitle_codes[0]; ++languages)
	{
		const char* code = subtitle_codes[languages];
		state.subtitle_lang_choices[languages] = (ui_form_choice){.value = languages,
		                                                          .text = df_language_name(df_cs(code))};
		if (cstr_eq(s->subtitle_language, code)) state.form_data.subtitle_language_idx = languages;
	}
	// Preserve an unlisted language or disconnected device when saving unrelated changes.
	if (s->subtitle_language[0] && !state.form_data.subtitle_language_idx)
	{
		state.subtitle_lang_choices[languages] = (ui_form_choice){.value = languages,
		                                                          .text = df_cs(s->subtitle_language)};
		state.form_data.subtitle_language_idx = languages++;
	}

	state.sound_choices[0] = (ui_form_choice){.label = DF_T_AUDIO_DEVICE_DEFAULT};
	state.sound_count = 1;
	size_t count = 0;
	const dd_status audio = pf_audio_devices((pf_audio_device_slice){state.sound_devices + 1, OPT_MAX_CHOICES - 2},
	                                         &count);
	if (audio == DD_OK || audio == DD_TOO_SMALL)
	{
		for (uint32_t i = 1; i <= count && i < OPT_MAX_CHOICES - 1; ++i)
		{
			const pf_audio_device* device = &state.sound_devices[i];
			state.sound_choices[i] = (ui_form_choice){.value = i, .text = df_cs(device->name)};
			if (cstr_eq(s->sound_device, device->id)) state.form_data.sound_device_idx = i;
			++state.sound_count;
		}
	}
	else if (audio != DD_UNSUPPORTED) df_log(df_cs("Audio outputs"), dd_status_name(audio));
	if (s->sound_device[0] && !state.form_data.sound_device_idx)
	{
		const uint32_t i = state.sound_count++;
		state.sound_choices[i] = (ui_form_choice){.value = OPT_MAX_CHOICES, .text = df_cs(s->sound_device)};
		state.form_data.sound_device_idx = OPT_MAX_CHOICES;
	}

	state.screen_choices[0] = (ui_form_choice){.label = DF_T_SCREEN_AUTOMATIC};
	state.screen_count = 1;
	pf_monitor monitors[16];
	count = 0;
	dd_status screens = pf_monitors((pf_monitor_slice){monitors, 16}, &count);
	if (screens == DD_OK || screens == DD_TOO_SMALL)
	{
		df_array choices;
		df_array_init(&choices, sizeof(df_options_screen_choice));
		screens = df_screen_choices((pf_monitor_slice){monitors, count < 16 ? count : 16}, &choices);
		for (size_t j = 0; j < choices.count; ++j)
		{
			const uint32_t i = state.screen_count++;
			state.screen_items[i] = *(const df_options_screen_choice*)df_array_at(&choices, j);
			state.screen_choices[i] = (ui_form_choice){.value = i, .text = df_cs(state.screen_items[i].name)};
			if (cstr_eq(s->other_screen, state.screen_items[i].id)) state.form_data.screen_idx = i;
		}
		df_array_free(&choices);
	}
	if (screens != DD_OK && screens != DD_UNSUPPORTED) df_log(df_cs("Screens"), dd_status_name(screens));
	if (s->other_screen[0] && !state.form_data.screen_idx)
	{
		const uint32_t i = state.screen_count++;
		state.screen_choices[i] = (ui_form_choice){.value = OPT_MAX_CHOICES,
		                                           .text = df_cs(s->other_screen_name[0] ? s->other_screen_name
		                                                                                 : s->other_screen)};
		state.form_data.screen_idx = OPT_MAX_CHOICES;
	}
	for (size_t i = 0; i < sizeof playback_fields / sizeof playback_fields[0]; ++i)
	{
		ui_form_field* field = &playback_fields[i];
		if (field->label == DF_T_AUDIO_OUTPUT_TITLE)
		{
			field->choices = state.sound_choices;
			field->choice_count = state.sound_count;
		}
		if (field->label == DF_T_COMMAND_OTHER_SCREEN)
		{
			field->choices = state.screen_choices;
			field->choice_count = state.screen_count;
		}
		if (field->label == DF_T_SUBTITLE_LANGUAGE_LABEL)
		{
			field->choices = state.subtitle_lang_choices;
			field->choice_count = languages;
		}
	}
}

static void build_stored_form(df_settings* out, const dd_allocator* alloc)
{
	sync_controls_to_form_data();
	*out = state.form_data.settings;
	df_array_init(&out->favorite_searches, sizeof(df_favorite_search));
	out->favorite_searches.alloc = alloc;
	store_folder_rows(&out->collection);

	out->subtitles = (df_subtitle_mode)state.form_data.subtitles_mode;
	const uint32_t language = state.form_data.subtitle_language_idx;
	if (language < sizeof subtitle_codes / sizeof subtitle_codes[0])
		df_text_copy(dd_slice_of(out->subtitle_language, sizeof out->subtitle_language),
		             df_cs(subtitle_codes[language]));
	const uint32_t sound = state.form_data.sound_device_idx;
	if (sound < state.sound_count)
		df_text_copy(dd_slice_of(out->sound_device, sizeof out->sound_device), df_cs(state.sound_devices[sound].id));
	const uint32_t screen = state.form_data.screen_idx;
	if (screen < state.screen_count && !cstr_eq(out->other_screen, state.screen_items[screen].id))
	{
		df_text_copy(dd_slice_of(out->other_screen, sizeof out->other_screen), df_cs(state.screen_items[screen].id));
		df_text_copy(dd_slice_of(out->other_screen_name, sizeof out->other_screen_name),
		             df_cs(state.screen_items[screen].name));
	}
	out->repeat = (df_repeat_mode)state.form_data.repeat_mode;
	out->zoom_navigator = (df_zoom_navigator_mode)state.form_data.navigator_mode;

	split_lines_to_stored(dd_string_cstr(state.form_data.on_this_day_folders),
	                      dd_slice_of(out->on_this_day_folders, sizeof out->on_this_day_folders), '\n');
	split_lines_to_stored(dd_string_cstr(state.form_data.on_this_day_people),
	                      dd_slice_of(out->on_this_day_people, sizeof out->on_this_day_people), '\n');
	(void)df_parse_favorite_searches(dd_string_cstr(state.form_data.favorite_searches), &out->favorite_searches);
}

static void refresh_folder_rows(bool update_ui)
{
	sync_controls_to_form_data();
	if (update_ui)
	{
		store_folder_rows(&state.form_data.settings.collection);
	}
	df_array listed;
	df_array roots;
	df_array types;
	df_array without;
	df_array_init(&listed, sizeof(dd_string));
	df_array_init(&roots, sizeof(dd_string));
	df_array_init(&types, sizeof(opt_parsed_lib_type));
	df_array_init(&without, sizeof(dd_string));

	(void)df_library_type_folders(&state.form_data.settings.collection, &state.local, &listed);
	(void)df_collection_root_folders(&state.form_data.settings.collection, &state.local, &roots);
	parse_library_types_str(dd_string_cstr(state.form_data.settings.collection.library_types), &types);
	(void)df_parse_folders_without_subfolders(dd_string_cstr(state.form_data.settings.collection.without_subfolders),
	                                          &without);

	const dd_string* lp = (const dd_string*)listed.p;
	const dd_string* rp = (const dd_string*)roots.p;
	uint32_t count = (uint32_t)(listed.count < OPT_MAX_FOLDER_CHOICES ? listed.count : OPT_MAX_FOLDER_CHOICES);

	for (uint32_t i = 0; i < count; ++i)
	{
		opt_folder_row* row = &state.folder_rows[i];
		memset(row, 0, sizeof *row);
		row->folder = lp[i];
		df_text_copy(dd_slice_of(row->path_text, sizeof row->path_text), row->folder);
		row->path_label.control.flags = UI_TOOLTIP;
		for (size_t ri = 0; ri < roots.count; ++ri)
		{
			if (txt_icmp(rp[ri], lp[i]) == 0)
			{
				row->is_root = true;
				break;
			}
		}
		row->subfolders_check.value = UI_CHECK_ON;
		row->subfolders_check.control.flags = row->is_root ? UI_TOOLTIP : UI_HIDDEN;
		if (row->is_root)
		{
			const dd_string* wp = (const dd_string*)without.p;
			for (size_t wi = 0; wi < without.count; ++wi)
			{
				if (txt_icmp(wp[wi], lp[i]) == 0)
				{
					row->subfolders_check.value = UI_CHECK_OFF;
					break;
				}
			}
		}
		df_library_kind kind = DF_LIBRARY_KIND_AUTOMATIC;

		const opt_parsed_lib_type* tp = (const opt_parsed_lib_type*)types.p;
		for (size_t ti = 0; ti < types.count; ++ti)
		{
			if (txt_icmp(tp[ti].folder, lp[i]) == 0)
			{
				kind = tp[ti].kind;
				break;
			}
		}

		row->kind_dropdown.value = (uint32_t)(OPT_KIND_FIRST + kind);
	}

	state.folders_repeat.count = count;
	df_array_free(&listed);
	df_array_free(&roots);
	df_array_free(&types);
	df_array_free(&without);

	if (update_ui && ui_view_shown(&state.view))
	{
		ui_show(&state.view, OPT_ID_COL_FOLDERS_EMPTY, count == 0);
		ui_show(&state.view, OPT_ID_COL_FOLDERS_REPEAT, count > 0);
		ui_update(&state.view, OPT_ID_COL_FOLDERS_REPEAT);
	}
}

#define OPT_FORM_BINDING(control_id, fields_array)                                                                     \
	{(control_id), (fields_array), (uint32_t)(sizeof(fields_array) / sizeof((fields_array)[0]))}

static const struct
{
	uint32_t id;
	const ui_form_field* fields;
	uint32_t count;
} form_bindings[] = {
	OPT_FORM_BINDING(OPT_ID_FORM_VIEWING, viewing_fields),
	OPT_FORM_BINDING(OPT_ID_FORM_SORT, sort_fields),
	OPT_FORM_BINDING(OPT_ID_FORM_PLAYBACK, playback_fields),
	OPT_FORM_BINDING(OPT_ID_FORM_ON_THIS_DAY, on_this_day_fields),
	OPT_FORM_BINDING(OPT_ID_FORM_SIDEBAR, sidebar_fields),
	OPT_FORM_BINDING(OPT_ID_FORM_EDITING, editing_fields),
	OPT_FORM_BINDING(OPT_ID_FORM_ENCODING, encoding_fields),
	OPT_FORM_BINDING(OPT_ID_FORM_GENERAL, general_fields),
	OPT_FORM_BINDING(OPT_ID_FORM_UPDATES, updates_fields),
	OPT_FORM_BINDING(OPT_ID_FORM_ADVANCED, advanced_fields),
};

#undef OPT_FORM_BINDING

static void bind_all_forms(void)
{
	if (!ui_view_shown(&state.view))
	{
		return;
	}
	++state.form_gen;

	for (size_t i = 0; i < sizeof form_bindings / sizeof form_bindings[0]; ++i)
	{
		const ui_form form = form_bindings[i].id == OPT_ID_FORM_ENCODING
		                         ? encoding_form()
		                         : (ui_form){.fields = form_bindings[i].fields,
		                                     .field_count = form_bindings[i].count,
		                                     .generation = state.form_gen,
		                                     .data = dd_slice_of(&state.form_data, sizeof state.form_data)};
		const dd_status st = ui_bind_form(&state.view, form_bindings[i].id, form);
		if (st != DD_OK)
		{
			df_log(df_cs("Options form"), dd_status_name(st));
		}
	}
}

/* ---- Public API ---------------------------------------------------------------------------------------------- */

static void load_local_folders(void)
{
	memset(&state.local, 0, sizeof state.local);
	(void)sys_known_folder_path(SYS_KNOWN_PICTURES, dd_slice_of(state.local_storage[0], DF_PATH_CAP),
	                            &state.local.pictures, NULL);
	(void)sys_known_folder_path(SYS_KNOWN_VIDEO, dd_slice_of(state.local_storage[1], DF_PATH_CAP), &state.local.video,
	                            NULL);
	(void)sys_known_folder_path(SYS_KNOWN_MUSIC, dd_slice_of(state.local_storage[2], DF_PATH_CAP), &state.local.music,
	                            NULL);
	(void)sys_known_folder_path(SYS_KNOWN_ONEDRIVE_PICTURES, dd_slice_of(state.local_storage[3], DF_PATH_CAP),
	                            &state.local.onedrive_pictures, NULL);
	(void)sys_known_folder_path(SYS_KNOWN_ONEDRIVE_VIDEO, dd_slice_of(state.local_storage[4], DF_PATH_CAP),
	                            &state.local.onedrive_video, NULL);
	(void)sys_known_folder_path(SYS_KNOWN_ONEDRIVE_MUSIC, dd_slice_of(state.local_storage[5], DF_PATH_CAP),
	                            &state.local.onedrive_music, NULL);
}

static void (*test_pause_media)(void* ctx) = NULL;
static void (*test_resume_media)(void* ctx) = NULL;
static void* test_pause_ctx = NULL;

static void options_open(df_options_section section, const df_options_local_folders* local)
{
	if (df_view_state_instance()->view_mode == DF_VIEW_TYPE_OPTIONS)
	{
		return;
	}

	++state.folder_session;
	if (local != NULL)
	{
		state.local = *local;
	}
	else
	{
		load_local_folders();
	}
	df_array_free(&state.form_data.settings.favorite_searches);
	memset(&state.form_data, 0, sizeof state.form_data);
	state.form_data.settings = *df_setting();
	df_array_init(&state.form_data.settings.favorite_searches, sizeof(df_favorite_search));
	state.form_data.settings.favorite_searches.alloc = df_alloc_process();
	(void)df_array_copy(&state.form_data.settings.favorite_searches, &df_setting()->favorite_searches);

	const df_settings* s = &state.form_data.settings;
	split_lines_to_stored(dd_string_cstr(s->collection.more_folders),
	                      dd_slice_of(state.more_buf, sizeof state.more_buf), '\r');
	split_lines_to_stored(dd_string_cstr(s->on_this_day_folders),
	                      dd_slice_of(state.form_data.on_this_day_folders, sizeof state.form_data.on_this_day_folders),
	                      '\r');
	split_lines_to_stored(dd_string_cstr(s->on_this_day_people),
	                      dd_slice_of(state.form_data.on_this_day_people, sizeof state.form_data.on_this_day_people),
	                      '\r');
	size_t fav_len = 0;
	(void)df_format_favorite_searches((df_favorite_search_view){(const df_favorite_search*)s->favorite_searches.p,
	                                                            s->favorite_searches.count},
	                                  dd_slice_of(state.form_data.favorite_searches,
	                                              sizeof state.form_data.favorite_searches),
	                                  &fav_len);

	state.form_data.subtitles_mode = (uint32_t)s->subtitles;
	editing_fields[0].label = df_wastebasket_text(DF_T_OPTIONS_CONFIRM_DEL, DF_T_OPTIONS_CONFIRM_DEL_TRASH);
	playback_choices(s);
	state.form_data.repeat_mode = (uint32_t)s->repeat;
	state.form_data.navigator_mode = (uint32_t)(s->zoom_navigator == DF_ZOOM_NAVIGATOR_MODE_OFF
	                                                ? DF_ZOOM_NAVIGATOR_MODE_OFF
	                                                : DF_ZOOM_NAVIGATOR_MODE_AUTO_HIDE);

	state.chk_pictures.value = s->collection.pictures ? UI_CHECK_ON : UI_CHECK_OFF;
	state.chk_video.value = s->collection.video ? UI_CHECK_ON : UI_CHECK_OFF;
	state.chk_music.value = s->collection.music ? UI_CHECK_ON : UI_CHECK_OFF;
	state.chk_od_pictures.value = s->collection.onedrive_pictures ? UI_CHECK_ON : UI_CHECK_OFF;
	state.chk_od_video.value = s->collection.onedrive_video ? UI_CHECK_ON : UI_CHECK_OFF;
	state.chk_od_music.value = s->collection.onedrive_music ? UI_CHECK_ON : UI_CHECK_OFF;
	state.chk_dropbox.value = s->collection.drop_box ? UI_CHECK_ON : UI_CHECK_OFF;
	state.chk_read_nfo.value = s->read_nfo ? UI_CHECK_ON : UI_CHECK_OFF;
	state.faces_photos.value = s->faces.photos ? UI_CHECK_ON : UI_CHECK_OFF;
	state.faces_videos.value = s->faces.videos ? UI_CHECK_ON : UI_CHECK_OFF;

	df_text_copy(dd_slice_of(state.chk_pictures_buf, sizeof state.chk_pictures_buf), state.local.pictures);
	df_text_copy(dd_slice_of(state.chk_video_buf, sizeof state.chk_video_buf), state.local.video);
	df_text_copy(dd_slice_of(state.chk_music_buf, sizeof state.chk_music_buf), state.local.music);
	df_text_copy(dd_slice_of(state.chk_od_pictures_buf, sizeof state.chk_od_pictures_buf),
	             state.local.onedrive_pictures);
	df_text_copy(dd_slice_of(state.chk_od_video_buf, sizeof state.chk_od_video_buf), state.local.onedrive_video);
	df_text_copy(dd_slice_of(state.chk_od_music_buf, sizeof state.chk_od_music_buf), state.local.onedrive_music);
	df_text_copy(dd_slice_of(state.chk_dropbox_buf, sizeof state.chk_dropbox_buf), state.local.dropbox_photos);

	refresh_folder_rows(false);

	df_array_free(&state.opened.favorite_searches);
	build_stored_form(&state.opened, df_alloc_process());
	state.has_edit = true;
	state.section = section;

	df_view_state_pause(df_view_state_instance());
	if (!state.paused_media)
	{
		state.paused_media = true;
		if (test_pause_media != NULL)
		{
			test_pause_media(test_pause_ctx);
		}
	}
	df_view_state_set_view_mode(df_view_state_instance(), DF_VIEW_TYPE_OPTIONS);
}

void df_view_options_open(df_options_section section)
{
	options_open(section, NULL);
}

void df_view_options_open_for_test(void)
{
	const df_options_local_folders local = {0};
	options_open(DF_OPTIONS_SECTION_TOP, &local);
}

void df_view_options_cancel(void)
{
	if (state.paused_media)
	{
		state.paused_media = false;
		if (test_resume_media != NULL)
		{
			test_resume_media(test_pause_ctx);
		}
	}
	df_view_state_set_view_mode(df_view_state_instance(), DF_VIEW_TYPE_ITEMS);
}

void df_view_options_help(void)
{
	(void)sys_open_url(DF_OPTIONS_DOCS_URL, NULL);
}

bool df_view_options_has_changes(void)
{
	if (!state.has_edit)
	{
		return false;
	}
	df_settings* current = &state.stored_scratch;
	build_stored_form(current, df_alloc());
	const bool changed = df_edited_options_differ(current, &state.opened) ||
	                     current->faces.photos != state.opened.faces.photos ||
	                     current->faces.videos != state.opened.faces.videos;
	df_array_free(&current->favorite_searches);
	return changed;
}

void df_view_options_save(void)
{
	if (!state.has_edit)
	{
		df_view_options_cancel();
		return;
	}

	df_settings* edited = &state.stored_scratch;
	build_stored_form(edited, df_alloc());
	df_settings* cur = df_setting();

	const bool collection_changed = memcmp(&edited->collection, &cur->collection, sizeof(df_settings_index)) != 0;
	const bool language_changed = strcmp(edited->language, cur->language) != 0;
	const bool sound_device_changed = strcmp(edited->sound_device, cur->sound_device) != 0;
	const bool screen_changed = !cstr_eq(edited->other_screen, cur->other_screen);
	const bool read_nfo_changed = edited->read_nfo != cur->read_nfo;
	const bool fp = edited->faces.photos;
	const bool fv = edited->faces.videos;
	const bool faces_changed = fp != cur->faces.photos || fv != cur->faces.videos;
	const bool on_this_day_changed = strcmp(edited->on_this_day_folders, cur->on_this_day_folders) != 0 ||
	                                 strcmp(edited->on_this_day_people, cur->on_this_day_people) != 0;

	df_apply_edited_options(edited, cur);
	df_array_free(&edited->favorite_searches);

	df_view_state* vs = df_view_state_instance();
	if (screen_changed) df_frame_update_other_screen();
	if (sound_device_changed)
	{
		df_view_state_change_audio_device(vs, dd_string_cstr(cur->sound_device));
	}
	if (on_this_day_changed)
	{
		df_view_state_forget_on_this_day(vs);
	}

	uint32_t invalid = DF_VIEW_INVALID_REFRESH_ITEMS | DF_VIEW_INVALID_MEDIA_ELEMENTS | DF_VIEW_INVALID_OPTIONS_SAVE;
	if (collection_changed)
	{
		invalid |= DF_VIEW_INVALID_INDEX;
	}
	if (read_nfo_changed)
	{
		invalid |= DF_VIEW_INVALID_INDEX_SUMMARY;
	}
	df_frame_invalidate_view(invalid);

	df_view_options_cancel();

	if (faces_changed)
	{
		df_turn_on_face_search(vs, fp, fv, NULL, NULL);
	}
	if (language_changed)
	{
		(void)df_text_set_language(dd_string_cstr(cur->language), NULL);
	}
}

/* ---- Leave confirmation -------------------------------------------------------------------------------------- */

static df_options_leave_choice (*test_leave_prompt)(void) = NULL;

static void on_leave_dialog_done(void* ctx, uint32_t button)
{
	(void)ctx;
	if (button == DF_DIALOG_CUSTOM1)
	{
		df_view_options_save();
	}
	else if (button == DF_DIALOG_CUSTOM2)
	{
		df_view_options_cancel();
	}
}

static bool options_leave(void)
{
	if (!df_view_options_has_changes())
	{
		df_view_options_cancel();
		return true;
	}

	if (test_leave_prompt != NULL)
	{
		switch (test_leave_prompt())
		{
		case DF_OPTIONS_LEAVE_STAY: return false;
		case DF_OPTIONS_LEAVE_SAVE: df_view_options_save(); return true;
		case DF_OPTIONS_LEAVE_DISCARD: df_view_options_cancel(); return true;
		}
		return false;
	}

	df_dialog_spec spec;
	memset(&spec, 0, sizeof spec);
	spec.title = df_tt(DF_T_OPTIONS_TITLE);
	spec.icon = DF_ICON_SETTINGS;
	spec.text = df_tt(DF_T_OPTIONS_UNSAVED_PROMPT);
	spec.buttons[0] = DF_DIALOG_CUSTOM1;
	spec.buttons[1] = DF_DIALOG_CUSTOM2;
	spec.buttons[2] = DF_DIALOG_CANCEL;
	spec.button_text[0] = df_tt(DF_T_SAVE_CHANGES);
	spec.button_text[1] = df_tt(DF_T_BUTTON_DONT_SAVE);
	spec.button_text[2] = df_tt(DF_T_BUTTON_CANCEL);
	spec.default_button = DF_DIALOG_CUSTOM1;
	(void)df_dialog_show(&spec, on_leave_dialog_done, NULL);
	return false;
}

/* ---- df_view_ops callbacks ----------------------------------------------------------------------------------- */

static ui_view* options_view_ptr(void)
{
	return &state.view;
}

static void options_activate(df_view_state* s, ld_size extent)
{
	(void)s;
	(void)extent;
	if (!state.has_edit)
	{
		df_view_options_open(DF_OPTIONS_SECTION_TOP);
	}
	bind_all_forms();

	if (ui_view_shown(&state.view))
	{
		ui_show(&state.view, OPT_ID_COL_LOCAL_OD_PICTURES, state.local.onedrive_pictures.len > 0);
		ui_show(&state.view, OPT_ID_COL_LOCAL_OD_VIDEO, state.local.onedrive_video.len > 0);
		ui_show(&state.view, OPT_ID_COL_LOCAL_OD_MUSIC, state.local.onedrive_music.len > 0);
		ui_show(&state.view, OPT_ID_COL_LOCAL_DROPBOX, state.local.dropbox_photos.len > 0);
		ui_show(&state.view, OPT_ID_COL_ADD_FOLDER, (pf_capabilities() & PF_CAP_FILE_DIALOGS) != 0);
		ui_show(&state.view, OPT_ID_COL_FOLDERS_EMPTY, state.folders_repeat.count == 0);
		ui_show(&state.view, OPT_ID_COL_FOLDERS_REPEAT, state.folders_repeat.count > 0);
		state.scroll.scroll.offset.y = 0.0;
		ui_update_view(&state.view);
		if (state.section == DF_OPTIONS_SECTION_SIDEBAR)
		{
			const dd_status st = ui_view_timer(&state.view, OPT_TIMER_SHOW_SECTION, 1);
			if (st != DD_OK) df_log(df_cs("Options sidebar"), dd_status_name(st));
		}
	}
}

static void options_deactivate(df_view_state* s)
{
	(void)s;
	if (ui_view_shown(&state.view))
	{
		for (size_t i = 0; i < sizeof form_bindings / sizeof form_bindings[0]; ++i)
		{
			ui_unbind(&state.view, form_bindings[i].id);
		}
	}
	df_array_free(&state.form_data.settings.favorite_searches);
	df_array_free(&state.opened.favorite_searches);
	state.has_edit = false;
	if (state.paused_media)
	{
		state.paused_media = false;
		if (test_resume_media != NULL)
		{
			test_resume_media(test_pause_ctx);
		}
	}
}

static bool options_can_exit(df_view_state* s)
{
	(void)s;
	return !df_view_options_has_changes() || options_leave();
}

static bool options_escape(df_view_state* s)
{
	(void)s;
	(void)options_leave();
	return true;
}

static void options_exit(df_view_state* s)
{
	(void)s;
	(void)options_leave();
}

static dd_string options_title(df_view_state* s)
{
	(void)s;
	const dd_string t = df_tt(DF_T_OPTIONS_TITLE);
	const int n = snprintf(state.title_buf, sizeof state.title_buf, "Diffractor: %.*s", (int)t.len, (const char*)t.p);
	return n > 0 ? dd_string_make((const uint8_t*)state.title_buf, (size_t)n) : t;
}

static const df_view_bars* options_bars(df_view_state* s)
{
	(void)s;
	static df_view_bars bars;
	static const df_bar_entry bottom[] = {{.command = DF_CMD_OPTIONS_HELP},
	                                      {.command = DF_CMD_OPTIONS_CANCEL},
	                                      {.command = DF_CMD_OPTIONS_SAVE}};
	bars = df_task_view_bars((df_bar_entry_view){bottom, 3});
	return &bars;
}

static void on_delete_faces_done(void* ctx, bool deleted)
{
	(void)ctx;
	/* The index can be cleared even when the separate request to forget names failed. */
	const df_settings* current = df_setting();
	if (deleted ||
	    ((state.opened.faces.photos || state.opened.faces.videos) && !current->faces.photos && !current->faces.videos))
	{
		state.faces_photos.value = UI_CHECK_OFF;
		state.faces_videos.value = UI_CHECK_OFF;
		state.opened.faces.photos = false;
		state.opened.faces.videos = false;
		ui_update(&state.view, OPT_ID_FACES_PHOTOS);
		ui_update(&state.view, OPT_ID_FACES_VIDEOS);
	}
}

static uint64_t folder_token(void)
{
	return (UINT64_C(0x4F505446) << 32) | state.folder_session;
}

static dd_status append_folder(dd_string folder)
{
	const dd_string draft = df_cs(state.more_buf);
	for (size_t pos = 0; pos < draft.len;)
	{
		size_t end = pos;
		while (end < draft.len && draft.p[end] != '\r' && draft.p[end] != '\n')
		{
			++end;
		}
		if (txt_icmp(txt_str_trim((dd_string){draft.p + pos, end - pos}), folder) == 0)
		{
			return DD_OK;
		}
		pos = end + 1;
	}
	const bool separate = draft.len != 0 && draft.p[draft.len - 1] != '\r' && draft.p[draft.len - 1] != '\n';
	char text[sizeof state.more_buf];
	if (folder.len >= sizeof text - draft.len - (size_t)separate)
	{
		return DD_TOO_LARGE;
	}
	const dd_slice_u8 buf = dd_slice_of(text, sizeof text);
	df_text_copy(buf, draft);
	if (separate) df_text_append(buf, df_cs("\r"));
	df_text_append(buf, folder);
	const dd_status st = ui_set_text(&state.view, OPT_ID_COL_MORE_EDIT, df_cs(text));
	if (st == DD_OK) refresh_folder_rows(true);
	return st;
}

static void folder_error(dd_status st)
{
	df_log(df_cs("Options: add folder"), dd_status_name(st));
	(void)df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_ADD_FOLDER), dd_status_name(st), NULL, NULL);
}

static uint32_t options_view_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	if (df_frame_task_event(view, e, DF_VIEW_TYPE_OPTIONS))
	{
		return UI_DONE;
	}
	(void)app;

	if (e->type == UI_EV_POSTED && e->in.posted.token == folder_token())
	{
		if (state.has_edit && e->in.posted.generation == view->generation)
		{
			const pf_paths_block* picked = pf_paths_check(e->in.posted.payload);
			if (picked != NULL && (picked->flags & PF_PATHS_CANCELLED) == 0 && pf_paths_count(picked) != 0)
			{
				const dd_status st = append_folder(pf_paths_at(picked, 0));
				if (st != DD_OK) folder_error(st);
			}
		}
		return UI_DONE;
	}
	if (e->type == UI_Q_TOOLTIP)
	{
		if (e->id == OPT_ID_COL_HEADER_DESC)
		{
			(void)ui_reply_text(reply, df_tt(DF_T_COLLECTION_TITLE));
			(void)ui_reply_detail(reply, df_tt(DF_T_COLLECTION_INFO));
			return UI_ANSWERED;
		}
		if (e->id == OPT_ID_COL_FOLDER_PATH && e->item < state.folders_repeat.count)
		{
			(void)ui_reply_text(reply, state.folder_rows[e->item].folder);
			return UI_ANSWERED;
		}
		if (e->id == OPT_ID_COL_FOLDER_CHECK && e->item < state.folders_repeat.count)
		{
			uint8_t text[DF_PATH_CAP];
			(void)ui_reply_text(reply, df_format1(df_tt(DF_T_OPTIONS_INCLUDE_SUBFOLDERS),
			                                      state.folder_rows[e->item].folder, dd_slice_of(text, sizeof text)));
			return UI_ANSWERED;
		}
		if (e->id == OPT_ID_COL_READ_NFO)
		{
			(void)ui_reply_text(reply, df_tt(DF_T_OPTIONS_READ_NFO));
			return UI_ANSWERED;
		}
	}
	if (e->type == UI_EV_TIMER && e->id == OPT_TIMER_SHOW_SECTION)
	{
		(void)ui_view_timer(view, OPT_TIMER_SHOW_SECTION, 0);
		state.scroll.scroll.offset.y += (double)(state.sidebar_header.control.bounds.y - state.scroll.control.bounds.y -
		                                         OPT_VIEW_PAD);
		ui_update_view(view);
		return UI_DONE;
	}
	if (e->type == UI_EV_PRESS)
	{
		if (e->id == OPT_ID_COL_ADD_FOLDER)
		{
			const pf_file_dialog dialog = {.kind = PF_DIALOG_FOLDER,
			                               .window = DF_WINDOW_MAIN,
			                               .view = view,
			                               .token = folder_token(),
			                               .generation = view->generation,
			                               .title = df_tt(DF_T_ADD_FOLDER)};
			const dd_status st = pf_file_dialog_show(&dialog);
			if (st != DD_OK) folder_error(st);
			return UI_DONE;
		}
		if (e->id == OPT_ID_COL_INFO_LINK)
		{
			df_view_options_help();
			return UI_DONE;
		}
		if (e->id == OPT_ID_MAINT_COMPACT)
		{
			df_index_maintenance_invoke(df_view_state_instance());
			return UI_DONE;
		}
		if (e->id == OPT_ID_FACES_DELETE)
		{
			df_delete_face_data(df_view_state_instance(), on_delete_faces_done, NULL);
			return UI_DONE;
		}
	}
	else if (e->type == UI_EV_TOGGLE)
	{
		if (e->id >= OPT_ID_COL_LOCAL_PICTURES && e->id <= OPT_ID_COL_LOCAL_DROPBOX)
		{
			refresh_folder_rows(true);
			return UI_DONE;
		}
	}
	else if (e->type == UI_EV_CHANGE && e->id == OPT_ID_FORM_ENCODING && (e->item == 2 || e->item == 4 || e->item == 6))
	{
		++state.form_gen;
		const dd_status st = ui_bind_form(view, OPT_ID_FORM_ENCODING, encoding_form());
		if (st != DD_OK)
		{
			df_log(df_cs("Options encoding form"), dd_status_name(st));
		}
		return UI_DONE;
	}
	else if (e->type == UI_EV_CHANGE && e->id == OPT_ID_COL_MORE_EDIT)
	{
		refresh_folder_rows(true);
		return UI_DONE;
	}
	return df_frame_common_event(view, e, reply);
}

const df_view_ops df_view_options_ops = {
	.type = DF_VIEW_TYPE_OPTIONS,
	.view = options_view_ptr,
	.fn = options_view_fn,
	.activate = options_activate,
	.deactivate = options_deactivate,
	.can_exit = options_can_exit,
	.confirm_exit = options_can_exit,
	.escape = options_escape,
	.exit = options_exit,
	.title = options_title,
	.bars = options_bars,
};

void df_view_options_set_leave_prompt_for_test(df_options_leave_choice (*fn)(void))
{
	test_leave_prompt = fn;
}

df_settings* df_view_options_editing_for_test(void)
{
	return state.has_edit ? &state.form_data.settings : NULL;
}

dd_string df_view_options_favorite_searches_for_test(void)
{
	return state.has_edit ? dd_string_cstr(state.form_data.favorite_searches) : df_string_empty();
}

void df_view_options_set_favorite_searches_for_test(dd_string text)
{
	if (state.has_edit)
	{
		df_text_copy(dd_slice_of((uint8_t*)state.form_data.favorite_searches, sizeof state.form_data.favorite_searches),
		             text);
	}
}

uint64_t df_view_options_folder_token_for_test(void)
{
	return folder_token();
}

void df_view_options_set_more_folders_for_test(dd_string text)
{
	if (state.has_edit)
	{
		df_text_copy(dd_slice_of(state.more_buf, sizeof state.more_buf), text);
		sync_controls_to_form_data();
		refresh_folder_rows(false);
	}
}

void df_view_options_set_media_pause_for_test(void (*pause_fn)(void* ctx), void (*resume_fn)(void* ctx), void* ctx)
{
	test_pause_media = pause_fn;
	test_resume_media = resume_fn;
	test_pause_ctx = ctx;
	state.paused_media = false;
}

bool df_view_options_folder_subfolders_for_test(dd_string folder, bool* out_subfolders)
{
	if (!state.has_edit || out_subfolders == NULL)
	{
		return false;
	}
	for (uint32_t i = 0; i < state.folders_repeat.count && i < OPT_MAX_FOLDER_CHOICES; ++i)
	{
		if (txt_icmp(state.folder_rows[i].folder, folder) == 0)
		{
			*out_subfolders = state.folder_rows[i].subfolders_check.value != UI_CHECK_OFF;
			return true;
		}
	}
	return false;
}

bool df_view_options_set_folder_subfolders_for_test(dd_string folder, bool subfolders)
{
	if (!state.has_edit)
	{
		return false;
	}
	for (uint32_t i = 0; i < state.folders_repeat.count && i < OPT_MAX_FOLDER_CHOICES; ++i)
	{
		if (txt_icmp(state.folder_rows[i].folder, folder) == 0)
		{
			state.folder_rows[i].subfolders_check.value = subfolders ? UI_CHECK_ON : UI_CHECK_OFF;
			sync_controls_to_form_data();
			return true;
		}
	}
	return false;
}
