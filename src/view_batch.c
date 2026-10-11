// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Shared preview and processing view for batch conversion, metadata, and date tools.

#include "view_batch.h"
#include "app.h"
#include "app_command_ids.h"
#include "app_settings.h"
#include "app_text.h"
#include "files.h"
#include "model.h"
#include "model_dates.h"
#include "model_index.h"
#include "ui_dialog.h"
#include "libdesktop/platform/dialogs.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/sys/transfer.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/wildcard.h"
#include "libdesktop/ui/controls.h"

#include <stdio.h>

enum
{
	ID_BATCH_SPLIT = DF_BATCH_ID_SPLIT,
	ID_BATCH_SCROLL = DF_BATCH_ID_SCROLL,
	ID_BATCH_MODE_SWITCH = DF_BATCH_ID_MODE_SWITCH,
	/* Convert */
	ID_BATCH_CONV_INFO = DF_BATCH_ID_CONV_INFO,
	ID_BATCH_CONV_FOLDER = DF_BATCH_ID_CONV_FOLDER,
	ID_BATCH_CONV_FOLDER_BROWSE = DF_BATCH_ID_CONV_FOLDER_BROWSE,
	ID_BATCH_CONV_FORMAT_RADIO = DF_BATCH_ID_CONV_FORMAT_RADIO,
	ID_BATCH_CONV_LIMIT_CHECK = DF_BATCH_ID_CONV_LIMIT_CHECK,
	ID_BATCH_CONV_MAX_SIDE = DF_BATCH_ID_CONV_MAX_SIDE,
	ID_BATCH_CONV_COLLISION_RADIO = DF_BATCH_ID_CONV_COLLISION_RADIO,
	ID_BATCH_CONV_FORMAT_SWITCH = DF_BATCH_ID_CONV_FORMAT_SWITCH,
	ID_BATCH_CONV_JPEG_QUALITY = DF_BATCH_ID_CONV_JPEG_QUALITY,
	ID_BATCH_CONV_WEBP_QUALITY = DF_BATCH_ID_CONV_WEBP_QUALITY,
	ID_BATCH_CONV_WEBP_LOSSLESS = DF_BATCH_ID_CONV_WEBP_LOSSLESS,
	ID_BATCH_CONV_JXL_QUALITY = DF_BATCH_ID_CONV_JXL_QUALITY,
	ID_BATCH_CONV_JXL_LOSSLESS = DF_BATCH_ID_CONV_JXL_LOSSLESS,
	ID_BATCH_CONV_AVIF_QUALITY = DF_BATCH_ID_CONV_AVIF_QUALITY,
	ID_BATCH_CONV_AVIF_LOSSLESS = DF_BATCH_ID_CONV_AVIF_LOSSLESS,
	ID_BATCH_CONV_JPEG_QUALITY_NUMBER = 240,
	ID_BATCH_CONV_WEBP_QUALITY_NUMBER,
	ID_BATCH_CONV_JXL_QUALITY_NUMBER,
	ID_BATCH_CONV_AVIF_QUALITY_NUMBER,
	/* Metadata */
	ID_BATCH_META_INFO = DF_BATCH_ID_META_INFO,
	ID_BATCH_META_SET_TITLE,
	ID_BATCH_META_TITLE,
	ID_BATCH_META_SET_COMMENT,
	ID_BATCH_META_COMMENT,
	ID_BATCH_META_SET_SYNOPSIS,
	ID_BATCH_META_SYNOPSIS,
	ID_BATCH_META_SET_ARTIST,
	ID_BATCH_META_ARTIST,
	ID_BATCH_META_SET_CAPTION,
	ID_BATCH_META_CAPTION,
	ID_BATCH_META_SET_ALBUM,
	ID_BATCH_META_ALBUM,
	ID_BATCH_META_SET_ALBUM_ARTIST,
	ID_BATCH_META_ALBUM_ARTIST,
	ID_BATCH_META_SET_GENRE,
	ID_BATCH_META_GENRE,
	ID_BATCH_META_SET_TV_SHOW,
	ID_BATCH_META_TV_SHOW,
	ID_BATCH_META_SET_RATING,
	ID_BATCH_META_RATING,
	ID_BATCH_META_SET_YEAR,
	ID_BATCH_META_YEAR,
	ID_BATCH_META_SET_ORIGINAL,
	ID_BATCH_META_ORIGINAL,
	ID_BATCH_META_ORIGINAL_CUR,
	ID_BATCH_META_SET_CREATED,
	ID_BATCH_META_CREATED,
	ID_BATCH_META_CREATED_CUR,
	ID_BATCH_META_MODIFIED_CUR,
	ID_BATCH_META_SET_EPISODE,
	ID_BATCH_META_EPISODE_X,
	ID_BATCH_META_EPISODE_Y,
	ID_BATCH_META_SET_SEASON,
	ID_BATCH_META_SEASON,
	ID_BATCH_META_SET_TRACK,
	ID_BATCH_META_TRACK_X,
	ID_BATCH_META_TRACK_Y,
	ID_BATCH_META_SET_DISK,
	ID_BATCH_META_DISK_X,
	ID_BATCH_META_DISK_Y,
	ID_BATCH_META_SET_COPY_NOTICE,
	ID_BATCH_META_COPY_NOTICE,
	ID_BATCH_META_SET_COPY_CREATOR,
	ID_BATCH_META_COPY_CREATOR,
	ID_BATCH_META_SET_COPY_SOURCE,
	ID_BATCH_META_COPY_SOURCE,
	ID_BATCH_META_SET_COPY_CREDIT,
	ID_BATCH_META_COPY_CREDIT,
	ID_BATCH_META_SET_COPY_URL,
	ID_BATCH_META_COPY_URL,
	/* Adjust date */
	ID_BATCH_DATE_INFO,
	ID_BATCH_DATE_START,
	/* Table */
	ID_BATCH_TABLE,
	ID_BATCH_CONV_ICON,
	ID_BATCH_META_ICON,
	ID_BATCH_DATE_ICON,
	DF_BATCH_BROWSE_TOKEN = 0x42415431
};

typedef struct df_batch_view_block
{
	ui_view view;
	ui_split_state split;
	ui_scroll_state scroll;
	ui_switch_state mode_switch;

	/* Convert controls */
	ui_box_state conv_header;
	ui_canvas_state conv_icon;
	ui_label_state conv_title;
	ui_box_state conv_sep[4];
	ui_label_state conv_help_label;
	ui_label_state conv_info;
	char conv_info_buf[DF_LINE_CAP];
	ui_label_state conv_folder_label;
	ui_edit_state conv_folder;
	char conv_folder_buf[DF_PATH_CAP];
	ui_button_state conv_folder_browse;
	ui_radio_state conv_format_radio;
	ui_check_state conv_limit_check;
	ui_number_state conv_max_side;
	ui_radio_state conv_collision_radio;
	ui_switch_state conv_format_switch;
	ui_label_state conv_jpeg_label;
	ui_slider_state conv_jpeg_quality;
	ui_number_state conv_jpeg_quality_number;
	ui_label_state conv_jpeg_hdr_label;
	ui_label_state conv_png_hdr_label;
	ui_label_state conv_webp_label;
	ui_slider_state conv_webp_quality;
	ui_number_state conv_webp_quality_number;
	ui_check_state conv_webp_lossless;
	ui_label_state conv_webp_hdr_label;
	ui_label_state conv_jxl_label;
	ui_slider_state conv_jxl_quality;
	ui_number_state conv_jxl_quality_number;
	ui_check_state conv_jxl_lossless;
	ui_label_state conv_jxl_hdr_label;
	ui_label_state conv_avif_label;
	ui_slider_state conv_avif_quality;
	ui_number_state conv_avif_quality_number;
	ui_check_state conv_avif_lossless;
	ui_label_state conv_avif_hdr_label;

	/* Metadata controls */
	ui_box_state meta_summary;
	ui_canvas_state meta_icon;
	ui_label_state meta_title_label;
	ui_box_state meta_cards[4];
	ui_label_state meta_headings[4];
	ui_label_state meta_help_label;
	ui_label_state meta_info;
	char meta_info_buf[DF_LINE_CAP];
	ui_label_state meta_select_label;
	ui_check_state set_title;
	ui_edit_state title_edit;
	char title_buf[DF_LINE_CAP];
	ui_check_state set_comment;
	ui_edit_state comment_edit;
	char comment_buf[DF_MESSAGE_CAP];
	ui_check_state set_synopsis;
	ui_edit_state synopsis_edit;
	char synopsis_buf[DF_MESSAGE_CAP];
	ui_check_state set_artist;
	ui_edit_state artist_edit;
	char artist_buf[DF_LINE_CAP];
	ui_check_state set_caption;
	ui_edit_state caption_edit;
	char caption_buf[DF_MESSAGE_CAP];
	ui_check_state set_album;
	ui_edit_state album_edit;
	char album_buf[DF_LINE_CAP];
	ui_check_state set_album_artist;
	ui_edit_state album_artist_edit;
	char album_artist_buf[DF_LINE_CAP];
	ui_check_state set_genre;
	ui_edit_state genre_edit;
	char genre_buf[DF_LINE_CAP];
	ui_label_state meta_genre_help_label;
	ui_check_state set_tv_show;
	ui_edit_state tv_show_edit;
	char tv_show_buf[DF_LINE_CAP];
	ui_check_state set_rating;
	ui_number_state rating_num;
	ui_check_state set_year;
	ui_number_state year_num;
	ui_check_state set_original;
	ui_edit_state original_edit;
	char original_buf[64];
	ui_label_state original_cur;
	char original_cur_buf[DF_LINE_CAP];
	ui_check_state set_created;
	ui_edit_state created_edit;
	char created_buf[64];
	ui_label_state created_cur;
	char created_cur_buf[DF_LINE_CAP];
	ui_label_state modified_cur;
	char modified_cur_buf[DF_LINE_CAP];
	ui_check_state set_episode;
	ui_number_state episode_x;
	ui_label_state episode_of;
	ui_number_state episode_y;
	ui_check_state set_season;
	ui_number_state season_num;
	ui_check_state set_track;
	ui_number_state track_x;
	ui_label_state track_of;
	ui_number_state track_y;
	ui_check_state set_disk;
	ui_number_state disk_x;
	ui_label_state disk_of;
	ui_number_state disk_y;
	ui_check_state set_copy_notice;
	ui_edit_state copy_notice_edit;
	char copy_notice_buf[DF_LINE_CAP];
	ui_check_state set_copy_creator;
	ui_edit_state copy_creator_edit;
	char copy_creator_buf[DF_LINE_CAP];
	ui_check_state set_copy_source;
	ui_edit_state copy_source_edit;
	char copy_source_buf[DF_LINE_CAP];
	ui_check_state set_copy_credit;
	ui_edit_state copy_credit_edit;
	char copy_credit_buf[DF_LINE_CAP];
	ui_check_state set_copy_url;
	ui_edit_state copy_url_edit;
	char copy_url_buf[DF_LINE_CAP];

	/* Adjust date controls */
	ui_box_state date_sep[2];
	ui_label_state date_help_label;
	ui_box_state date_header;
	ui_canvas_state date_icon;
	ui_label_state date_title;
	ui_label_state date_info;
	char date_info_buf[DF_LINE_CAP];
	ui_label_state date_help1_label;
	ui_label_state date_help2_label;
	ui_label_state date_help3_label;
	ui_label_state date_start_label;
	ui_edit_state date_start_edit;
	char date_start_buf[64];

	/* Review table */
	ui_table_state table;
	df_list_message list_message;
} df_batch_view_block;

#define BATCH_META_CARD(i, title_id, n)                                                                                \
	{.kind = UI_COLUMN,                                                                                                \
	 .children = (n) + 1,                                                                                              \
	 .gap = DF_GAP_CONTROL,                                                                                            \
	 .pad = 8,                                                                                                         \
	 .flags = UI_PANEL,                                                                                                \
	 .state = (uint32_t)offsetof(df_batch_view_block, meta_cards[i])},                                                 \
	{                                                                                                                  \
		.kind = UI_LABEL, .label = (title_id), .style = UI_TEXT_HEADING, .flags = UI_WRAP,                             \
		.state = (uint32_t)offsetof(df_batch_view_block, meta_headings[i])                                             \
	}

static ui_def batch_view_def[] = {
	{.kind = UI_SPLIT,
     .children = 2,
     .id = ID_BATCH_SPLIT,
     .state = offsetof(df_batch_view_block, split),
     .style = UI_SPLIT_ROW,
     .flags = UI_SPLIT_RATIO,
     .min = 260.0},
	DF_LIST_TABLE_ROWS(ID_BATCH_TABLE, offsetof(df_batch_view_block, table),
                       offsetof(df_batch_view_block, list_message)),
	{.kind = UI_SCROLL,
     .children = 1,
     .id = ID_BATCH_SCROLL,
     .state = offsetof(df_batch_view_block, scroll),
     .style = UI_SCROLL_VERTICAL},
	{.kind = UI_SWITCH, .children = 3, .id = ID_BATCH_MODE_SWITCH, .state = offsetof(df_batch_view_block, mode_switch)},

	/* Child 0: Convert */
	{.kind = UI_COLUMN, .children = 11, .pad = 8, .gap = DF_GAP_CONTROL},
	{.kind = UI_COLUMN,
     .children = 2,
     .pad = 8,
     .gap = DF_GAP_CONTROL,
     .flags = UI_PANEL,
     .state = offsetof(df_batch_view_block, conv_header)},
	{.kind = UI_ROW, .children = 2, .gap = 8},
	{.kind = UI_CANVAS,
     .id = ID_BATCH_CONV_ICON,
     .width = 36,
     .height = 36,
     .icon = DF_ICON_CONVERT,
     .state = offsetof(df_batch_view_block, conv_icon)},
	{.kind = UI_LABEL,
     .grow = 1,
     .style = UI_TEXT_HEADING,
     .flags = UI_WRAP,
     .label = DF_T_COMMAND_CONVERT_OR_RESIZE,
     .state = offsetof(df_batch_view_block, conv_title)},
	{.kind = UI_LABEL,
     .label = DF_T_CONVERT_INFO,
     .flags = UI_WRAP,
     .state = offsetof(df_batch_view_block, conv_help_label)},
	{.kind = UI_LABEL,
     .id = ID_BATCH_CONV_INFO,
     .state = offsetof(df_batch_view_block, conv_info),
     .buffer = offsetof(df_batch_view_block, conv_info_buf),
     .capacity = sizeof(((df_batch_view_block*)0)->conv_info_buf),
     .flags = UI_WRAP},
	{.kind = UI_SEPARATOR, .state = (uint32_t)offsetof(df_batch_view_block, conv_sep[0])},
	{.kind = UI_LABEL, .label = DF_T_DESTINATION_FOLDER, .state = offsetof(df_batch_view_block, conv_folder_label)},
	{.kind = UI_ROW, .children = 2, .gap = 4},
	{.kind = UI_EDIT,
     .id = ID_BATCH_CONV_FOLDER,
     .grow = 1,
     .state = offsetof(df_batch_view_block, conv_folder),
     .buffer = offsetof(df_batch_view_block, conv_folder_buf),
     .capacity = sizeof(((df_batch_view_block*)0)->conv_folder_buf),
     .style = UI_EDIT_PATH},
	{.kind = UI_BUTTON,
     .id = ID_BATCH_CONV_FOLDER_BROWSE,
     .label = DF_T_BROWSE_FOR_FOLDER,
     .icon = DF_ICON_FOLDER,
     .state = offsetof(df_batch_view_block, conv_folder_browse),
     .style = UI_BUTTON_ICON,
     .flags = UI_TOOLTIP},
	{.kind = UI_RADIO,
     .children = 5,
     .id = ID_BATCH_CONV_FORMAT_RADIO,
     .state = offsetof(df_batch_view_block, conv_format_radio),
     .style = UI_RADIO_COLUMN},
	{.kind = UI_LABEL, .id = 1, .label = DF_T_JPEG_BEST},
	{.kind = UI_LABEL, .id = 2, .label = DF_T_PNG_BEST},
	{.kind = UI_LABEL, .id = 3, .label = DF_T_WEBP_BEST},
	{.kind = UI_LABEL, .id = 4, .label = DF_T_JXL_BEST},
	{.kind = UI_LABEL, .id = 5, .label = DF_T_AVIF_BEST},
	{.kind = UI_SEPARATOR, .state = (uint32_t)offsetof(df_batch_view_block, conv_sep[1])},
	{.kind = UI_ROW, .children = 2, .gap = 6},
	{.kind = UI_CHECK,
     .id = ID_BATCH_CONV_LIMIT_CHECK,
     .grow = 1,
     .label = DF_T_LIMIT_OUTPUT_DIMENSIONS,
     .state = offsetof(df_batch_view_block, conv_limit_check)},
	{.kind = UI_NUMBER,
     .id = ID_BATCH_CONV_MAX_SIDE,
     .width = 80,
     .state = offsetof(df_batch_view_block, conv_max_side),
     .min = 0.0,
     .max = 32768.0,
     .step = 1.0},
	{.kind = UI_RADIO,
     .children = 4,
     .id = ID_BATCH_CONV_COLLISION_RADIO,
     .state = offsetof(df_batch_view_block, conv_collision_radio),
     .style = UI_RADIO_COLUMN,
     .label = DF_T_COLLISION_POLICY_LABEL},
	{.kind = UI_LABEL, .id = DF_COLLISION_BLOCK_RUN + 10, .label = DF_T_COLLISION_BLOCK},
	{.kind = UI_LABEL, .id = DF_COLLISION_SKIP + 10, .label = DF_T_COLLISION_SKIP},
	{.kind = UI_LABEL, .id = DF_COLLISION_AUTO_RENAME + 10, .label = DF_T_COLLISION_RENAME},
	{.kind = UI_LABEL, .id = DF_COLLISION_REPLACE + 10, .label = DF_T_COLLISION_REPLACE},
	{.kind = UI_SEPARATOR, .state = (uint32_t)offsetof(df_batch_view_block, conv_sep[2])},
	{.kind = UI_SWITCH,
     .children = 5,
     .id = ID_BATCH_CONV_FORMAT_SWITCH,
     .state = offsetof(df_batch_view_block, conv_format_switch)},
	/* Format 0: JPEG */
	{.kind = UI_COLUMN, .children = 2, .gap = DF_GAP_COMPACT},
	{.kind = UI_ROW, .children = 2, .gap = 6, .flags = UI_WRAP},
	{.kind = UI_LABEL,
     .width = 128,
     .flags = UI_WRAP,
     .label = DF_T_OPTIONS_JPEG_QUALITY,
     .state = offsetof(df_batch_view_block, conv_jpeg_label)},
	{.kind = UI_ROW, .children = 2, .gap = 6, .grow = 1},
	{.kind = UI_SLIDER,
     .id = ID_BATCH_CONV_JPEG_QUALITY,
     .width = 48,
     .label = DF_T_OPTIONS_JPEG_QUALITY,
     .grow = 1,
     .state = offsetof(df_batch_view_block, conv_jpeg_quality),
     .min = 1.0,
     .max = 100.0,
     .step = 1.0},
	{.kind = UI_NUMBER,
     .id = ID_BATCH_CONV_JPEG_QUALITY_NUMBER,
     .label = DF_T_OPTIONS_JPEG_QUALITY,
     .width = 56,
     .style = UI_NUMBER_PLAIN,
     .state = offsetof(df_batch_view_block, conv_jpeg_quality_number),
     .min = 1.0,
     .max = 100.0,
     .step = 1.0},
	{.kind = UI_LABEL,
     .label = DF_T_CONVERT_JPEG_HDR,
     .flags = UI_WRAP,
     .state = offsetof(df_batch_view_block, conv_jpeg_hdr_label)},
	/* Format 1: PNG */
	{.kind = UI_COLUMN, .children = 1, .gap = DF_GAP_COMPACT},
	{.kind = UI_LABEL,
     .label = DF_T_CONVERT_GAIN_MAP_LEFT_OUT,
     .flags = UI_WRAP,
     .state = offsetof(df_batch_view_block, conv_png_hdr_label)},
	/* Format 2: WebP */
	{.kind = UI_COLUMN, .children = 3, .gap = DF_GAP_COMPACT},
	{.kind = UI_ROW, .children = 2, .gap = 6, .flags = UI_WRAP},
	{.kind = UI_LABEL,
     .width = 128,
     .flags = UI_WRAP,
     .label = DF_T_OPTIONS_WEBP_QUALITY,
     .state = (uint32_t)offsetof(df_batch_view_block, conv_webp_label)},
	{.kind = UI_ROW, .children = 2, .gap = 6, .grow = 1},
	{.kind = UI_SLIDER,
     .id = ID_BATCH_CONV_WEBP_QUALITY,
     .width = 48,
     .label = DF_T_OPTIONS_WEBP_QUALITY,
     .grow = 1,
     .state = offsetof(df_batch_view_block, conv_webp_quality),
     .min = 1.0,
     .max = 100.0,
     .step = 1.0},
	{.kind = UI_NUMBER,
     .id = ID_BATCH_CONV_WEBP_QUALITY_NUMBER,
     .label = DF_T_OPTIONS_WEBP_QUALITY,
     .width = 56,
     .style = UI_NUMBER_PLAIN,
     .state = offsetof(df_batch_view_block, conv_webp_quality_number),
     .min = 1.0,
     .max = 100.0,
     .step = 1.0},
	{.kind = UI_CHECK,
     .id = ID_BATCH_CONV_WEBP_LOSSLESS,
     .label = DF_T_LOSSLESS_COMPRESSION,
     .state = offsetof(df_batch_view_block, conv_webp_lossless)},
	{.kind = UI_LABEL,
     .label = DF_T_CONVERT_WEBP_HDR,
     .flags = UI_WRAP,
     .state = offsetof(df_batch_view_block, conv_webp_hdr_label)},
	/* Format 3: JXL */
	{.kind = UI_COLUMN, .children = 3, .gap = DF_GAP_COMPACT},
	{.kind = UI_ROW, .children = 2, .gap = 6, .flags = UI_WRAP},
	{.kind = UI_LABEL,
     .width = 128,
     .flags = UI_WRAP,
     .label = DF_T_OPTIONS_JXL_QUALITY,
     .state = (uint32_t)offsetof(df_batch_view_block, conv_jxl_label)},
	{.kind = UI_ROW, .children = 2, .gap = 6, .grow = 1},
	{.kind = UI_SLIDER,
     .id = ID_BATCH_CONV_JXL_QUALITY,
     .width = 48,
     .label = DF_T_OPTIONS_JXL_QUALITY,
     .grow = 1,
     .state = offsetof(df_batch_view_block, conv_jxl_quality),
     .min = 1.0,
     .max = 100.0,
     .step = 1.0},
	{.kind = UI_NUMBER,
     .id = ID_BATCH_CONV_JXL_QUALITY_NUMBER,
     .label = DF_T_OPTIONS_JXL_QUALITY,
     .width = 56,
     .style = UI_NUMBER_PLAIN,
     .state = offsetof(df_batch_view_block, conv_jxl_quality_number),
     .min = 1.0,
     .max = 100.0,
     .step = 1.0},
	{.kind = UI_CHECK,
     .id = ID_BATCH_CONV_JXL_LOSSLESS,
     .label = DF_T_LOSSLESS_COMPRESSION,
     .state = offsetof(df_batch_view_block, conv_jxl_lossless)},
	{.kind = UI_LABEL,
     .label = DF_T_CONVERT_GAIN_MAP_LEFT_OUT,
     .flags = UI_WRAP,
     .state = offsetof(df_batch_view_block, conv_jxl_hdr_label)},
	/* Format 4: AVIF */
	{.kind = UI_COLUMN, .children = 3, .gap = DF_GAP_COMPACT},
	{.kind = UI_ROW, .children = 2, .gap = 6, .flags = UI_WRAP},
	{.kind = UI_LABEL,
     .width = 128,
     .flags = UI_WRAP,
     .label = DF_T_OPTIONS_AVIF_QUALITY,
     .state = (uint32_t)offsetof(df_batch_view_block, conv_avif_label)},
	{.kind = UI_ROW, .children = 2, .gap = 6, .grow = 1},
	{.kind = UI_SLIDER,
     .id = ID_BATCH_CONV_AVIF_QUALITY,
     .width = 48,
     .label = DF_T_OPTIONS_AVIF_QUALITY,
     .grow = 1,
     .state = offsetof(df_batch_view_block, conv_avif_quality),
     .min = 1.0,
     .max = 100.0,
     .step = 1.0},
	{.kind = UI_NUMBER,
     .id = ID_BATCH_CONV_AVIF_QUALITY_NUMBER,
     .label = DF_T_OPTIONS_AVIF_QUALITY,
     .width = 56,
     .style = UI_NUMBER_PLAIN,
     .state = offsetof(df_batch_view_block, conv_avif_quality_number),
     .min = 1.0,
     .max = 100.0,
     .step = 1.0},
	{.kind = UI_CHECK,
     .id = ID_BATCH_CONV_AVIF_LOSSLESS,
     .label = DF_T_LOSSLESS_COMPRESSION,
     .state = offsetof(df_batch_view_block, conv_avif_lossless)},
	{.kind = UI_LABEL,
     .label = DF_T_CONVERT_KEEPS_HDR,
     .flags = UI_WRAP,
     .state = offsetof(df_batch_view_block, conv_avif_hdr_label)},

	/* Child 1: Metadata */
	{.kind = UI_COLUMN, .children = 1, .pad = 12},
	{.kind = UI_COLUMN, .children = 2, .gap = DF_GAP_GROUP, .max_width = 1400, .align = UI_ALIGN_CENTRE},
	{.kind = UI_COLUMN,
     .children = 4,
     .pad = 8,
     .gap = DF_GAP_CONTROL,
     .flags = UI_PANEL,
     .state = offsetof(df_batch_view_block, meta_summary)},
	{.kind = UI_ROW, .children = 2, .gap = 8},
	{.kind = UI_CANVAS,
     .id = ID_BATCH_META_ICON,
     .width = 36,
     .height = 36,
     .icon = DF_ICON_EDIT_METADATA,
     .state = offsetof(df_batch_view_block, meta_icon)},
	{.kind = UI_LABEL,
     .grow = 1,
     .style = UI_TEXT_HEADING,
     .flags = UI_WRAP,
     .label = DF_T_COMMAND_EDIT_METADATA,
     .state = offsetof(df_batch_view_block, meta_title_label)},
	{.kind = UI_LABEL,
     .label = DF_T_EDIT_METADATA_INFO,
     .flags = UI_WRAP,
     .state = offsetof(df_batch_view_block, meta_help_label)},
	{.kind = UI_LABEL,
     .id = ID_BATCH_META_INFO,
     .state = offsetof(df_batch_view_block, meta_info),
     .buffer = offsetof(df_batch_view_block, meta_info_buf),
     .capacity = sizeof(((df_batch_view_block*)0)->meta_info_buf),
     .style = UI_TEXT_STRONG,
     .flags = UI_WRAP},
	{.kind = UI_LABEL,
     .label = DF_T_METADATA_SELECT_FIELD,
     .flags = UI_WRAP,
     .state = offsetof(df_batch_view_block, meta_select_label)},
	{.kind = UI_ROW, .children = 2, .gap = 12, .flags = UI_WRAP},
	{.kind = UI_COLUMN, .children = 2, .gap = DF_GAP_GROUP, .min_width = 324, .grow = 2, .align = UI_ALIGN_START},
	BATCH_META_CARD(0, DF_T_OPTIONS_SECTION_GENERAL, 10),
	{.kind = UI_CHECK,
     .id = ID_BATCH_META_SET_TITLE,
     .label = DF_T_PROP_NAME_TITLE,
     .state = offsetof(df_batch_view_block, set_title)},
	{.kind = UI_EDIT,
     .id = ID_BATCH_META_TITLE,
     .state = offsetof(df_batch_view_block, title_edit),
     .buffer = offsetof(df_batch_view_block, title_buf),
     .capacity = sizeof(((df_batch_view_block*)0)->title_buf)},
	{.kind = UI_CHECK,
     .id = ID_BATCH_META_SET_COMMENT,
     .label = DF_T_PROP_NAME_COMMENT,
     .state = offsetof(df_batch_view_block, set_comment)},
	{.kind = UI_EDIT,
     .id = ID_BATCH_META_COMMENT,
     .style = UI_EDIT_MULTILINE,
     .min_height = 96,
     .state = offsetof(df_batch_view_block, comment_edit),
     .buffer = offsetof(df_batch_view_block, comment_buf),
     .capacity = sizeof(((df_batch_view_block*)0)->comment_buf)},
	{.kind = UI_CHECK,
     .id = ID_BATCH_META_SET_SYNOPSIS,
     .label = DF_T_PROP_NAME_SYNOPSIS,
     .state = offsetof(df_batch_view_block, set_synopsis)},
	{.kind = UI_EDIT,
     .id = ID_BATCH_META_SYNOPSIS,
     .style = UI_EDIT_MULTILINE,
     .min_height = 112,
     .state = offsetof(df_batch_view_block, synopsis_edit),
     .buffer = offsetof(df_batch_view_block, synopsis_buf),
     .capacity = sizeof(((df_batch_view_block*)0)->synopsis_buf)},
	{.kind = UI_CHECK,
     .id = ID_BATCH_META_SET_ARTIST,
     .label = DF_T_PROP_NAME_ARTIST,
     .state = offsetof(df_batch_view_block, set_artist)},
	{.kind = UI_EDIT,
     .id = ID_BATCH_META_ARTIST,
     .state = offsetof(df_batch_view_block, artist_edit),
     .buffer = offsetof(df_batch_view_block, artist_buf),
     .capacity = sizeof(((df_batch_view_block*)0)->artist_buf)},
	{.kind = UI_CHECK,
     .id = ID_BATCH_META_SET_CAPTION,
     .label = DF_T_PROP_NAME_DESCRIPTION,
     .state = offsetof(df_batch_view_block, set_caption)},
	{.kind = UI_EDIT,
     .id = ID_BATCH_META_CAPTION,
     .style = UI_EDIT_MULTILINE,
     .min_height = 160,
     .state = offsetof(df_batch_view_block, caption_edit),
     .buffer = offsetof(df_batch_view_block, caption_buf),
     .capacity = sizeof(((df_batch_view_block*)0)->caption_buf)},
	BATCH_META_CARD(1, DF_T_COPYRIGHT_TITLE, 10),
	{.kind = UI_CHECK,
     .id = ID_BATCH_META_SET_COPY_NOTICE,
     .label = DF_T_COPYRIGHT_NOTICE,
     .state = offsetof(df_batch_view_block, set_copy_notice)},
	{.kind = UI_EDIT,
     .id = ID_BATCH_META_COPY_NOTICE,
     .style = UI_EDIT_MULTILINE,
     .min_height = 96,
     .state = offsetof(df_batch_view_block, copy_notice_edit),
     .buffer = offsetof(df_batch_view_block, copy_notice_buf),
     .capacity = sizeof(((df_batch_view_block*)0)->copy_notice_buf)},
	{.kind = UI_CHECK,
     .id = ID_BATCH_META_SET_COPY_CREATOR,
     .label = DF_T_COPYRIGHT_CREATOR,
     .state = offsetof(df_batch_view_block, set_copy_creator)},
	{.kind = UI_EDIT,
     .id = ID_BATCH_META_COPY_CREATOR,
     .state = offsetof(df_batch_view_block, copy_creator_edit),
     .buffer = offsetof(df_batch_view_block, copy_creator_buf),
     .capacity = sizeof(((df_batch_view_block*)0)->copy_creator_buf)},
	{.kind = UI_CHECK,
     .id = ID_BATCH_META_SET_COPY_SOURCE,
     .label = DF_T_COPYRIGHT_SOURCE,
     .state = offsetof(df_batch_view_block, set_copy_source)},
	{.kind = UI_EDIT,
     .id = ID_BATCH_META_COPY_SOURCE,
     .state = offsetof(df_batch_view_block, copy_source_edit),
     .buffer = offsetof(df_batch_view_block, copy_source_buf),
     .capacity = sizeof(((df_batch_view_block*)0)->copy_source_buf)},
	{.kind = UI_CHECK,
     .id = ID_BATCH_META_SET_COPY_CREDIT,
     .label = DF_T_COPYRIGHT_CREDIT,
     .state = offsetof(df_batch_view_block, set_copy_credit)},
	{.kind = UI_EDIT,
     .id = ID_BATCH_META_COPY_CREDIT,
     .state = offsetof(df_batch_view_block, copy_credit_edit),
     .buffer = offsetof(df_batch_view_block, copy_credit_buf),
     .capacity = sizeof(((df_batch_view_block*)0)->copy_credit_buf)},
	{.kind = UI_CHECK,
     .id = ID_BATCH_META_SET_COPY_URL,
     .label = DF_T_COPYRIGHT_URL,
     .state = offsetof(df_batch_view_block, set_copy_url)},
	{.kind = UI_EDIT,
     .id = ID_BATCH_META_COPY_URL,
     .state = offsetof(df_batch_view_block, copy_url_edit),
     .buffer = offsetof(df_batch_view_block, copy_url_buf),
     .capacity = sizeof(((df_batch_view_block*)0)->copy_url_buf)},

	{.kind = UI_COLUMN, .children = 2, .gap = DF_GAP_GROUP, .min_width = 240, .grow = 1, .align = UI_ALIGN_START},
	BATCH_META_CARD(2, DF_T_MEDIA_METADATA_TITLE, 19),
	{.kind = UI_CHECK,
     .id = ID_BATCH_META_SET_ALBUM,
     .label = DF_T_PROP_NAME_ALBUM,
     .state = offsetof(df_batch_view_block, set_album)},
	{.kind = UI_EDIT,
     .id = ID_BATCH_META_ALBUM,
     .state = offsetof(df_batch_view_block, album_edit),
     .buffer = offsetof(df_batch_view_block, album_buf),
     .capacity = sizeof(((df_batch_view_block*)0)->album_buf)},
	{.kind = UI_CHECK,
     .id = ID_BATCH_META_SET_ALBUM_ARTIST,
     .label = DF_T_ALBUM_ARTIST,
     .state = offsetof(df_batch_view_block, set_album_artist)},
	{.kind = UI_EDIT,
     .id = ID_BATCH_META_ALBUM_ARTIST,
     .state = offsetof(df_batch_view_block, album_artist_edit),
     .buffer = offsetof(df_batch_view_block, album_artist_buf),
     .capacity = sizeof(((df_batch_view_block*)0)->album_artist_buf)},
	{.kind = UI_CHECK,
     .id = ID_BATCH_META_SET_GENRE,
     .label = DF_T_PROP_NAME_GENRE,
     .state = offsetof(df_batch_view_block, set_genre)},
	{.kind = UI_EDIT,
     .id = ID_BATCH_META_GENRE,
     .state = offsetof(df_batch_view_block, genre_edit),
     .buffer = offsetof(df_batch_view_block, genre_buf),
     .capacity = sizeof(((df_batch_view_block*)0)->genre_buf)},
	{.kind = UI_LABEL,
     .label = DF_T_GENRE_SEPARATOR_HELP,
     .flags = UI_WRAP,
     .state = offsetof(df_batch_view_block, meta_genre_help_label)},
	{.kind = UI_CHECK,
     .id = ID_BATCH_META_SET_TV_SHOW,
     .label = DF_T_PROP_NAME_SHOW,
     .state = offsetof(df_batch_view_block, set_tv_show)},
	{.kind = UI_EDIT,
     .id = ID_BATCH_META_TV_SHOW,
     .state = offsetof(df_batch_view_block, tv_show_edit),
     .buffer = offsetof(df_batch_view_block, tv_show_buf),
     .capacity = sizeof(((df_batch_view_block*)0)->tv_show_buf)},
	{.kind = UI_CHECK,
     .id = ID_BATCH_META_SET_RATING,
     .label = DF_T_PROP_NAME_RATING,
     .state = offsetof(df_batch_view_block, set_rating)},
	{.kind = UI_NUMBER,
     .id = ID_BATCH_META_RATING,
     .width = 80,
     .state = offsetof(df_batch_view_block, rating_num),
     .min = 0.0,
     .max = 5.0,
     .step = 1.0},
	{.kind = UI_CHECK,
     .id = ID_BATCH_META_SET_EPISODE,
     .label = DF_T_PROP_NAME_EPISODE,
     .state = offsetof(df_batch_view_block, set_episode)},
	{.kind = UI_ROW, .children = 3, .gap = 4, .align = UI_ALIGN_CENTRE},
	{.kind = UI_NUMBER,
     .id = ID_BATCH_META_EPISODE_X,
     .width = 64,
     .state = offsetof(df_batch_view_block, episode_x),
     .min = 0.0,
     .max = 9999.0,
     .step = 1.0},
	{.kind = UI_LABEL, .label = DF_T_NUM_OF, .state = offsetof(df_batch_view_block, episode_of)},
	{.kind = UI_NUMBER,
     .id = ID_BATCH_META_EPISODE_Y,
     .width = 64,
     .state = offsetof(df_batch_view_block, episode_y),
     .min = 0.0,
     .max = 9999.0,
     .step = 1.0},
	{.kind = UI_CHECK,
     .id = ID_BATCH_META_SET_SEASON,
     .label = DF_T_PROP_NAME_SEASON,
     .state = offsetof(df_batch_view_block, set_season)},
	{.kind = UI_NUMBER,
     .id = ID_BATCH_META_SEASON,
     .width = 80,
     .state = offsetof(df_batch_view_block, season_num),
     .min = 0.0,
     .max = 9999.0,
     .step = 1.0},
	{.kind = UI_CHECK,
     .id = ID_BATCH_META_SET_TRACK,
     .label = DF_T_PROP_NAME_TRACK,
     .state = offsetof(df_batch_view_block, set_track)},
	{.kind = UI_ROW, .children = 3, .gap = 4, .align = UI_ALIGN_CENTRE},
	{.kind = UI_NUMBER,
     .id = ID_BATCH_META_TRACK_X,
     .width = 64,
     .state = offsetof(df_batch_view_block, track_x),
     .min = 0.0,
     .max = 9999.0,
     .step = 1.0},
	{.kind = UI_LABEL, .label = DF_T_NUM_OF, .state = offsetof(df_batch_view_block, track_of)},
	{.kind = UI_NUMBER,
     .id = ID_BATCH_META_TRACK_Y,
     .width = 64,
     .state = offsetof(df_batch_view_block, track_y),
     .min = 0.0,
     .max = 9999.0,
     .step = 1.0},
	{.kind = UI_CHECK,
     .id = ID_BATCH_META_SET_DISK,
     .label = DF_T_PROP_NAME_DISK,
     .state = offsetof(df_batch_view_block, set_disk)},
	{.kind = UI_ROW, .children = 3, .gap = 4, .align = UI_ALIGN_CENTRE},
	{.kind = UI_NUMBER,
     .id = ID_BATCH_META_DISK_X,
     .width = 64,
     .state = offsetof(df_batch_view_block, disk_x),
     .min = 0.0,
     .max = 9999.0,
     .step = 1.0},
	{.kind = UI_LABEL, .label = DF_T_NUM_OF, .state = offsetof(df_batch_view_block, disk_of)},
	{.kind = UI_NUMBER,
     .id = ID_BATCH_META_DISK_Y,
     .width = 64,
     .state = offsetof(df_batch_view_block, disk_y),
     .min = 0.0,
     .max = 9999.0,
     .step = 1.0},
	BATCH_META_CARD(3, DF_T_DATES_TITLE, 9),
	{.kind = UI_CHECK,
     .id = ID_BATCH_META_SET_YEAR,
     .label = DF_T_PROP_NAME_YEAR,
     .state = offsetof(df_batch_view_block, set_year)},
	{.kind = UI_NUMBER,
     .id = ID_BATCH_META_YEAR,
     .width = 80,
     .state = offsetof(df_batch_view_block, year_num),
     .min = 0.0,
     .max = 9999.0,
     .step = 1.0},
	{.kind = UI_CHECK,
     .id = ID_BATCH_META_SET_ORIGINAL,
     .label = DF_T_PROP_NAME_ORIGINAL,
     .state = offsetof(df_batch_view_block, set_original)},
	{.kind = UI_EDIT,
     .id = ID_BATCH_META_ORIGINAL,
     .state = offsetof(df_batch_view_block, original_edit),
     .buffer = offsetof(df_batch_view_block, original_buf),
     .capacity = sizeof(((df_batch_view_block*)0)->original_buf)},
	{.kind = UI_LABEL,
     .id = ID_BATCH_META_ORIGINAL_CUR,
     .state = offsetof(df_batch_view_block, original_cur),
     .buffer = offsetof(df_batch_view_block, original_cur_buf),
     .capacity = sizeof(((df_batch_view_block*)0)->original_cur_buf),
     .flags = UI_WRAP},
	{.kind = UI_CHECK,
     .id = ID_BATCH_META_SET_CREATED,
     .label = DF_T_PROP_NAME_CREATED,
     .state = offsetof(df_batch_view_block, set_created)},
	{.kind = UI_EDIT,
     .id = ID_BATCH_META_CREATED,
     .state = offsetof(df_batch_view_block, created_edit),
     .buffer = offsetof(df_batch_view_block, created_buf),
     .capacity = sizeof(((df_batch_view_block*)0)->created_buf)},
	{.kind = UI_LABEL,
     .id = ID_BATCH_META_CREATED_CUR,
     .state = offsetof(df_batch_view_block, created_cur),
     .buffer = offsetof(df_batch_view_block, created_cur_buf),
     .capacity = sizeof(((df_batch_view_block*)0)->created_cur_buf),
     .flags = UI_WRAP},
	{.kind = UI_LABEL,
     .id = ID_BATCH_META_MODIFIED_CUR,
     .state = offsetof(df_batch_view_block, modified_cur),
     .buffer = offsetof(df_batch_view_block, modified_cur_buf),
     .capacity = sizeof(((df_batch_view_block*)0)->modified_cur_buf),
     .flags = UI_WRAP},

	/* Child 2: Adjust date */
	{.kind = UI_COLUMN, .children = 9, .pad = 8, .gap = DF_GAP_CONTROL},
	{.kind = UI_COLUMN,
     .children = 2,
     .pad = 8,
     .gap = DF_GAP_CONTROL,
     .flags = UI_PANEL,
     .state = offsetof(df_batch_view_block, date_header)},
	{.kind = UI_ROW, .children = 2, .gap = 8},
	{.kind = UI_CANVAS,
     .id = ID_BATCH_DATE_ICON,
     .width = 36,
     .height = 36,
     .icon = DF_ICON_TIME,
     .state = offsetof(df_batch_view_block, date_icon)},
	{.kind = UI_LABEL,
     .grow = 1,
     .style = UI_TEXT_HEADING,
     .flags = UI_WRAP,
     .label = DF_T_COMMAND_ADJUST_DATE,
     .state = offsetof(df_batch_view_block, date_title)},
	{.kind = UI_LABEL,
     .label = DF_T_ADJUST_DATE_INFO,
     .flags = UI_WRAP,
     .state = offsetof(df_batch_view_block, date_help_label)},
	{.kind = UI_LABEL,
     .id = ID_BATCH_DATE_INFO,
     .state = offsetof(df_batch_view_block, date_info),
     .buffer = offsetof(df_batch_view_block, date_info_buf),
     .capacity = sizeof(((df_batch_view_block*)0)->date_info_buf),
     .flags = UI_WRAP},
	{.kind = UI_SEPARATOR, .state = (uint32_t)offsetof(df_batch_view_block, date_sep[0])},
	{.kind = UI_LABEL,
     .label = DF_T_ADJUST_DATE_HELP1,
     .flags = UI_WRAP,
     .state = offsetof(df_batch_view_block, date_help1_label)},
	{.kind = UI_LABEL,
     .label = DF_T_ADJUST_DATE_HELP2,
     .flags = UI_WRAP,
     .state = offsetof(df_batch_view_block, date_help2_label)},
	{.kind = UI_LABEL,
     .label = DF_T_ADJUST_DATE_HELP3,
     .flags = UI_WRAP,
     .state = offsetof(df_batch_view_block, date_help3_label)},
	{.kind = UI_SEPARATOR, .state = (uint32_t)offsetof(df_batch_view_block, date_sep[1])},
	{.kind = UI_LABEL,
     .label = DF_T_STARTING_DATE_LABEL,
     .flags = UI_WRAP,
     .state = offsetof(df_batch_view_block, date_start_label)},
	{.kind = UI_EDIT,
     .id = ID_BATCH_DATE_START,
     .state = offsetof(df_batch_view_block, date_start_edit),
     .buffer = offsetof(df_batch_view_block, date_start_buf),
     .capacity = sizeof(((df_batch_view_block*)0)->date_start_buf)},

};

#undef BATCH_META_CARD

typedef struct df_batch_metadata_seed
{
	char title[DF_LINE_CAP];
	char comment[DF_MESSAGE_CAP];
	char synopsis[DF_MESSAGE_CAP];
	char artist[DF_LINE_CAP];
	char caption[DF_MESSAGE_CAP];
	char album[DF_LINE_CAP];
	char album_artist[DF_LINE_CAP];
	char genre[DF_LINE_CAP];
	char show[DF_LINE_CAP];
	char copyright_notice[DF_LINE_CAP];
	char copyright_creator[DF_LINE_CAP];
	char copyright_source[DF_LINE_CAP];
	char copyright_credit[DF_LINE_CAP];
	char copyright_url[DF_LINE_CAP];
	int32_t rating;
	int32_t year;
	int32_t season;
	df_xy16 episode;
	df_xy16 track;
	df_xy16 disk;
	int64_t date_original;
	int64_t date_created;
} df_batch_metadata_seed;

typedef struct df_batch_state
{
	df_batch_view_block block;
	df_view_list list;
	df_batch_tool_mode mode;
	char title[DF_LINE_CAP];
	df_array convert_plan; /* df_convert_item_plan */
	bool plan_valid;
	bool reviewing;
	uint64_t plan_generation;
	df_array row_names; /* dd_string (interned) */
	int64_t original_start;
	int64_t new_start;
	bool new_start_seeded;
	int32_t metadata_rating;
	int32_t metadata_year;
	int64_t metadata_date_original;
	int64_t metadata_date_created;
	df_xy16 metadata_episode;
	int32_t metadata_season;
	df_xy16 metadata_track;
	df_xy16 metadata_disk;
	df_batch_metadata_seed metadata_seed;
	df_metadata_edits edits_scratch;
	df_array metadata_seeded_for; /* dd_string (interned) */
	bool metadata_seeded;
	bool title_mixed;
	bool focus_description;
	df_view_bars bars;
	df_view_menu context_menu;
} df_batch_state;

static df_batch_state state = {
	.block = {.view = {.def = batch_view_def,
                       .count = (uint32_t)(sizeof batch_view_def / sizeof batch_view_def[0]),
                       .size = sizeof(df_batch_view_block),
                       .name = DD_STR("batch")}},
};

/* ---- Helpers ------------------------------------------------------------------------------------------------- */

static dd_string convert_extension(void)
{
	const df_settings* cfg = df_setting();
	if (cfg->convert.to_png)
	{
		return df_cs(".png");
	}
	if (cfg->convert.to_webp)
	{
		return df_cs(".webp");
	}
	if (cfg->convert.to_jxl)
	{
		return df_cs(".jxl");
	}
	if (cfg->convert.to_avif)
	{
		return df_cs(".avif");
	}
	return df_cs(".jpg");
}

static uint32_t convert_format_index(void)
{
	const df_settings* cfg = df_setting();
	if (cfg->convert.to_png)
	{
		return 1;
	}
	if (cfg->convert.to_webp)
	{
		return 2;
	}
	if (cfg->convert.to_jxl)
	{
		return 3;
	}
	if (cfg->convert.to_avif)
	{
		return 4;
	}
	return 0;
}

static void choose_convert_format_index(uint32_t index)
{
	df_settings* cfg = df_setting();
	cfg->convert.to_jpeg = (index == 0);
	cfg->convert.to_png = (index == 1);
	cfg->convert.to_webp = (index == 2);
	cfg->convert.to_jxl = (index == 3);
	cfg->convert.to_avif = (index == 4);
}

int32_t df_convert_max_side(ld_size dimensions, int32_t max_side)
{
	if (max_side <= 0)
	{
		return 0;
	}
	bool known = dimensions.width > 0 && dimensions.height > 0;
	int32_t longest = dimensions.width > dimensions.height ? dimensions.width : dimensions.height;
	return (known && longest <= max_side) ? 0 : max_side;
}

static ld_size scale_dimensions(ld_size dims, int32_t max_side)
{
	if (df_convert_max_side(dims, max_side) == 0 || dims.width <= 0 || dims.height <= 0)
	{
		return dims;
	}
	if (dims.width >= dims.height)
	{
		int32_t cy = (int32_t)df_mul_div(dims.height, max_side, dims.width);
		return (ld_size){max_side, cy > 0 ? cy : 1};
	}
	int32_t cx = (int32_t)df_mul_div(dims.width, max_side, dims.height);
	return (ld_size){cx > 0 ? cx : 1, max_side};
}

static dd_string format_sys_date_time(int64_t instant, dd_slice_u8 out)
{
	if (!df_date_is_valid(instant))
	{
		if (out.len > 0)
		{
			out.p[0] = 0;
		}
		return (dd_string){out.p, 0};
	}
	size_t len = 0;
	(void)txt_date_to_xmp((txt_date){(uint64_t)instant}, out, &len);
	return df_text_of((dd_view_u8){out.p, out.len});
}

static bool agreed_date_str(const df_item_set* items, dd_string label, df_date_concept kind, dd_slice_u8 out)
{
	if (out.len > 0)
	{
		out.p[0] = 0;
	}
	if (items->items.count == 0)
	{
		return false;
	}

	int64_t value = 0;
	df_date_source source = DF_DATE_SOURCE_NONE;
	bool first = true;

	for (size_t i = 0; i < items->items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&items->items, i);
		const df_item_metadata* md = df_item_metadata_of(item);
		int64_t item_value = md != NULL ? df_date_pack_resolve(&md->dates, kind) : 0;
		df_date_source item_source = md != NULL ? df_date_pack_resolved_source(&md->dates, kind) : DF_DATE_SOURCE_NONE;

		if (first)
		{
			value = item_value;
			source = item_source;
			first = false;
		}
		else if (value != item_value || source != item_source)
		{
			return false;
		}
	}

	if (!df_date_is_valid(value))
	{
		return false;
	}

	char dt_buf[64];
	dd_string dt = format_sys_date_time(value, dd_slice_of(dt_buf, sizeof dt_buf));
	dd_string src = df_date_source_name(source);
	snprintf((char*)out.p, out.len, "%.*s: %.*s (%.*s)", (int)label.len, (const char*)label.p, (int)dt.len,
	         (const char*)dt.p, (int)src.len, (const char*)src.p);
	return true;
}

static void batch_bind_columns(void)
{
	if (state.mode == DF_BATCH_MODE_CONVERT)
	{
		static const df_text_id titles[DF_LIST_MAX_COLS] = {DF_T_SOURCE, DF_T_DESTINATION, DF_T_CHANGES, DF_TEXT_EMPTY,
		                                                    DF_TEXT_EMPTY};
		state.list.col_count = 3;
		df_view_list_set_columns(&state.list, titles, NULL, DF_T_NO_ITEMS_SELECTED_MESSAGE);
	}
	else if (state.mode == DF_BATCH_MODE_METADATA)
	{
		static const df_text_id titles[DF_LIST_MAX_COLS] = {DF_T_FILE, DF_T_CHANGES, DF_T_ACTION, DF_TEXT_EMPTY,
		                                                    DF_TEXT_EMPTY};
		state.list.col_count = 3;
		df_view_list_set_columns(&state.list, titles, NULL, DF_T_NO_ITEMS_SELECTED_MESSAGE);
	}
	else
	{
		static const df_text_id titles[DF_LIST_MAX_COLS] = {DF_T_FILE, DF_T_PROP_NAME_ORIGINAL, DF_T_AFTER, DF_T_SOURCE,
		                                                    DF_TEXT_EMPTY};
		state.list.col_count = 4;
		df_view_list_set_columns(&state.list, titles, NULL, DF_T_NO_ITEMS_SELECTED_MESSAGE);
	}
	df_view_list_bind(&state.list);
}

static void batch_append_blocked_reason(void)
{
	char blocked_buf[DF_LINE_CAP];
	dd_string blocked = df_batch_run_blocked_reason(dd_slice_of(blocked_buf, sizeof blocked_buf));
	if (blocked.len == 0)
	{
		return;
	}
	dd_string cur = df_cs(state.list.status);
	size_t at = 0;
	if (!txt_ifind(cur, blocked, &at))
	{
		if (cur.len > 0)
		{
			(void)df_text_append(dd_slice_of(state.list.status, sizeof state.list.status), df_cs("   "));
		}
		(void)df_text_append(dd_slice_of(state.list.status, sizeof state.list.status), blocked);
	}
}

/* ---- Metadata seeding & edits -------------------------------------------------------------------------------- */

static void batch_metadata_changes(df_metadata_edits* edits)
{
	const df_settings* cfg = df_setting();
	df_metadata_edits_init(edits);

	if (cfg->set_title)
	{
		edits->has_title = true;
		(void)df_text_copy(dd_slice_of(edits->title, sizeof edits->title), df_cs(state.block.title_buf));
	}
	if (cfg->set_comment)
	{
		edits->has_comment = true;
		(void)df_text_copy(dd_slice_of(edits->comment, sizeof edits->comment), df_cs(state.block.comment_buf));
	}
	if (cfg->set_synopsis)
	{
		edits->has_synopsis = true;
		(void)df_text_copy(dd_slice_of(edits->synopsis, sizeof edits->synopsis), df_cs(state.block.synopsis_buf));
	}
	if (cfg->set_rating)
	{
		edits->has_rating = true;
		edits->rating = state.metadata_rating;
	}
	if (cfg->set_year)
	{
		edits->has_year = true;
		edits->year = state.metadata_year;
	}
	if (cfg->set_original)
	{
		edits->has_date_original = true;
		edits->date_original = state.metadata_date_original;
	}
	if (cfg->set_created)
	{
		edits->has_date_created = true;
		edits->date_created = state.metadata_date_created;
	}
	if (cfg->set_episode)
	{
		edits->has_episode = true;
		edits->episode = state.metadata_episode;
	}
	if (cfg->set_season)
	{
		edits->has_season = true;
		edits->season = state.metadata_season;
	}
	if (cfg->set_track)
	{
		edits->has_track_num = true;
		edits->track_num = state.metadata_track;
	}
	if (cfg->set_disk)
	{
		edits->has_disk_num = true;
		edits->disk_num = state.metadata_disk;
	}
	if (cfg->set_artist)
	{
		edits->has_artist = true;
		(void)df_text_copy(dd_slice_of(edits->artist, sizeof edits->artist), df_cs(cfg->artist));
	}
	if (cfg->set_caption)
	{
		edits->has_description = true;
		(void)df_text_copy(dd_slice_of(edits->description, sizeof edits->description), df_cs(cfg->caption));
	}
	if (cfg->set_album)
	{
		edits->has_album = true;
		(void)df_text_copy(dd_slice_of(edits->album, sizeof edits->album), df_cs(cfg->album));
	}
	if (cfg->set_album_artist)
	{
		edits->has_album_artist = true;
		(void)df_text_copy(dd_slice_of(edits->album_artist, sizeof edits->album_artist), df_cs(cfg->album_artist));
	}
	if (cfg->set_genre)
	{
		edits->has_genre = true;
		(void)df_text_copy(dd_slice_of(edits->genre, sizeof edits->genre), df_cs(cfg->genre));
	}
	if (cfg->set_tv_show)
	{
		edits->has_show = true;
		(void)df_text_copy(dd_slice_of(edits->show, sizeof edits->show), df_cs(cfg->tv_show));
	}
	if (cfg->set_copyright_notice)
	{
		edits->has_copyright_notice = true;
		(void)df_text_copy(dd_slice_of(edits->copyright_notice, sizeof edits->copyright_notice),
		                   df_cs(cfg->copyright_notice));
	}
	if (cfg->set_copyright_creator)
	{
		edits->has_copyright_creator = true;
		(void)df_text_copy(dd_slice_of(edits->copyright_creator, sizeof edits->copyright_creator),
		                   df_cs(cfg->copyright_creator));
	}
	if (cfg->set_copyright_source)
	{
		edits->has_copyright_source = true;
		(void)df_text_copy(dd_slice_of(edits->copyright_source, sizeof edits->copyright_source),
		                   df_cs(cfg->copyright_source));
	}
	if (cfg->set_copyright_credit)
	{
		edits->has_copyright_credit = true;
		(void)df_text_copy(dd_slice_of(edits->copyright_credit, sizeof edits->copyright_credit),
		                   df_cs(cfg->copyright_credit));
	}
	if (cfg->set_copyright_url)
	{
		edits->has_copyright_url = true;
		(void)df_text_copy(dd_slice_of(edits->copyright_url, sizeof edits->copyright_url), df_cs(cfg->copyright_url));
	}
}

typedef enum df_meta_str_field
{
	DF_META_STR_TITLE = 0,
	DF_META_STR_COMMENT,
	DF_META_STR_SYNOPSIS,
	DF_META_STR_ARTIST,
	DF_META_STR_CAPTION,
	DF_META_STR_ALBUM,
	DF_META_STR_ALBUM_ARTIST,
	DF_META_STR_GENRE,
	DF_META_STR_SHOW,
	DF_META_STR_COPY_NOTICE,
	DF_META_STR_COPY_CREATOR,
	DF_META_STR_COPY_SOURCE,
	DF_META_STR_COPY_CREDIT,
	DF_META_STR_COPY_URL
} df_meta_str_field;

static dd_string get_meta_str_of(const df_item_metadata* md, df_meta_str_field f)
{
	const df_item_details* details = df_item_details_of(md);
	switch (f)
	{
	case DF_META_STR_TITLE: return df_interned_text(md->title);
	case DF_META_STR_COMMENT: return df_interned_text(details->comment);
	case DF_META_STR_SYNOPSIS: return df_interned_text(details->synopsis);
	case DF_META_STR_ARTIST: return df_interned_text(details->artist);
	case DF_META_STR_CAPTION: return df_interned_text(md->description);
	case DF_META_STR_ALBUM: return df_interned_text(details->album);
	case DF_META_STR_ALBUM_ARTIST: return df_interned_text(details->album_artist);
	case DF_META_STR_GENRE: return df_interned_text(details->genre);
	case DF_META_STR_SHOW: return df_interned_text(details->show);
	case DF_META_STR_COPY_NOTICE: return df_interned_text(details->copyright_notice);
	case DF_META_STR_COPY_CREATOR: return df_interned_text(details->copyright_creator);
	case DF_META_STR_COPY_SOURCE: return df_interned_text(details->copyright_source);
	case DF_META_STR_COPY_CREDIT: return df_interned_text(details->copyright_credit);
	case DF_META_STR_COPY_URL: return df_interned_text(details->copyright_url);
	}
	return (dd_string){NULL, 0};
}

static bool seed_str_field(const df_item_set* items, bool opening, dd_slice_u8 val, dd_slice_u8 seeded, bool* in_run,
                           df_meta_str_field field)
{
	if (!opening &&
	    !dd_string_eq(df_text_of((dd_view_u8){val.p, val.len}), df_text_of((dd_view_u8){seeded.p, seeded.len})))
	{
		return false;
	}

	bool has_held = false;
	dd_string held = {NULL, 0};
	bool differ = false;

	for (size_t i = 0; i < items->items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&items->items, i);
		const df_item_metadata* md = df_item_metadata_of(item);
		dd_string v = md != NULL ? get_meta_str_of(md, field) : (dd_string){NULL, 0};
		if (!has_held)
		{
			held = v;
			has_held = true;
		}
		else if (!dd_string_eq(held, v))
		{
			differ = true;
			break;
		}
	}

	dd_string chosen = (differ || !has_held) ? (dd_string){NULL, 0} : held;
	(void)df_text_copy(val, chosen);
	(void)df_text_copy(seeded, chosen);
	*in_run = false;
	static const uint32_t editors[] = {ID_BATCH_META_TITLE,        ID_BATCH_META_COMMENT,
	                                   ID_BATCH_META_SYNOPSIS,     ID_BATCH_META_ARTIST,
	                                   ID_BATCH_META_CAPTION,      ID_BATCH_META_ALBUM,
	                                   ID_BATCH_META_ALBUM_ARTIST, ID_BATCH_META_GENRE,
	                                   ID_BATCH_META_TV_SHOW,      ID_BATCH_META_COPY_NOTICE,
	                                   ID_BATCH_META_COPY_CREATOR, ID_BATCH_META_COPY_SOURCE,
	                                   ID_BATCH_META_COPY_CREDIT,  ID_BATCH_META_COPY_URL};
	for (size_t i = 0; i < state.block.view.count; ++i)
		if (batch_view_def[i].id == editors[field]) batch_view_def[i].label = differ ? DF_T_METADATA_ITEMS_DIFFER : 0;
	return differ;
}

/* Number and date controls always display a value, so put the cue beside their checkboxes. */
static void mixed_control(uint32_t id, bool differ)
{
	static const uint32_t checks[] = {ID_BATCH_META_SET_RATING,   ID_BATCH_META_SET_YEAR,   ID_BATCH_META_SET_SEASON,
	                                  ID_BATCH_META_SET_EPISODE,  ID_BATCH_META_SET_TRACK,  ID_BATCH_META_SET_DISK,
	                                  ID_BATCH_META_SET_ORIGINAL, ID_BATCH_META_SET_CREATED};
	static char labels[sizeof checks / sizeof checks[0]][DF_NAME_CAP];
	static uint32_t names[sizeof checks / sizeof checks[0]];
	for (size_t k = 0; k < sizeof checks / sizeof checks[0]; ++k)
	{
		if (checks[k] != id) continue;
		for (size_t i = 0; i < state.block.view.count; ++i)
		{
			ui_def* d = &batch_view_def[i];
			if (d->id != id) continue;
			if (d->label) names[k] = d->label;
			d->label = differ ? 0 : names[k];
			d->text = df_string_empty();
			if (differ)
			{
				const dd_slice_u8 label = dd_slice_of(labels[k], sizeof labels[k]);
				df_text_copy(label, df_tt(names[k]));
				df_text_append(label, df_cs(" - "));
				d->text = df_text_append(label, df_tt(DF_T_METADATA_ITEMS_DIFFER));
			}
			return;
		}
	}
}

static void seed_i32_field(const df_item_set* items, bool opening, int32_t* val, int32_t* seeded, bool* in_run,
                           int32_t (*get)(const df_item_metadata*), uint32_t id)
{
	if (!opening && *val != *seeded)
	{
		return;
	}
	bool has_held = false;
	int32_t held = 0;
	bool differ = false;

	for (size_t i = 0; i < items->items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&items->items, i);
		const df_item_metadata* md = df_item_metadata_of(item);
		int32_t v = md != NULL ? get(md) : 0;
		if (!has_held)
		{
			held = v;
			has_held = true;
		}
		else if (held != v)
		{
			differ = true;
			break;
		}
	}

	mixed_control(id, differ);
	*val = (differ || !has_held) ? 0 : held;
	*seeded = *val;
	*in_run = false;
}

static void seed_xy16_field(const df_item_set* items, bool opening, df_xy16* val, df_xy16* seeded, bool* in_run,
                            df_xy16 (*get)(const df_item_metadata*), uint32_t id)
{
	if (!opening && (val->x != seeded->x || val->y != seeded->y))
	{
		return;
	}
	bool has_held = false;
	df_xy16 held = {0, 0};
	bool differ = false;

	for (size_t i = 0; i < items->items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&items->items, i);
		const df_item_metadata* md = df_item_metadata_of(item);
		df_xy16 v = md != NULL ? get(md) : (df_xy16){0, 0};
		if (!has_held)
		{
			held = v;
			has_held = true;
		}
		else if (held.x != v.x || held.y != v.y)
		{
			differ = true;
			break;
		}
	}

	mixed_control(id, differ);
	*val = (differ || !has_held) ? (df_xy16){0, 0} : held;
	*seeded = *val;
	*in_run = false;
}

static void seed_date_field(const df_item_set* items, bool opening, int64_t* val, int64_t* seeded, bool* in_run,
                            df_date_concept kind)
{
	if (!opening && *val != *seeded)
	{
		return;
	}
	bool has_held = false;
	int64_t held = 0;
	bool differ = false;

	for (size_t i = 0; i < items->items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&items->items, i);
		const df_item_metadata* md = df_item_metadata_of(item);
		int64_t v = md != NULL ? df_date_pack_resolve(&md->dates, kind) : 0;
		if (!has_held)
		{
			held = v;
			has_held = true;
		}
		else if (held != v)
		{
			differ = true;
			break;
		}
	}

	mixed_control(kind == DF_DATE_CONCEPT_ORIGINAL ? ID_BATCH_META_SET_ORIGINAL : ID_BATCH_META_SET_CREATED, differ);
	*val = (!differ && has_held && df_date_is_valid(held)) ? held : sys_utc_now();
	*seeded = *val;
	*in_run = false;
}

static int32_t get_rating(const df_item_metadata* md)
{
	return (int32_t)md->rating;
}
static int32_t get_year(const df_item_metadata* md)
{
	return (int32_t)md->year;
}
static int32_t get_season(const df_item_metadata* md)
{
	return (int32_t)df_item_details_of(md)->season;
}
static df_xy16 get_episode(const df_item_metadata* md)
{
	return df_item_details_of(md)->episode;
}
static df_xy16 get_track(const df_item_metadata* md)
{
	return df_item_details_of(md)->track;
}
static df_xy16 get_disk(const df_item_metadata* md)
{
	return df_item_details_of(md)->disk;
}

static void batch_seed_metadata_fields(const df_view_state* s)
{
	if (state.mode != DF_BATCH_MODE_METADATA)
	{
		return;
	}

	const df_item_set* items = &s->selected;
	if (state.metadata_seeded && state.metadata_seeded_for.count == items->items.count)
	{
		bool same = true;
		for (size_t i = 0; i < items->items.count; ++i)
		{
			const df_item* item = (const df_item*)df_array_at(&items->items, i);
			char pbuf[DF_PATH_CAP];
			dd_string p = df_item_path(item, dd_slice_of(pbuf, sizeof pbuf));
			dd_string prev = *(const dd_string*)df_array_at(&state.metadata_seeded_for, i);
			if (!df_text_ieq(p, prev))
			{
				same = false;
				break;
			}
		}
		if (same)
		{
			return;
		}
	}

	bool opening = !state.metadata_seeded;
	state.metadata_seeded = true;
	if (state.metadata_seeded_for.stride == 0)
	{
		df_array_init(&state.metadata_seeded_for, sizeof(dd_string));
	}
	df_array_clear(&state.metadata_seeded_for);
	for (size_t i = 0; i < items->items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&items->items, i);
		char pbuf[DF_PATH_CAP];
		dd_string* slot = (dd_string*)df_array_push(&state.metadata_seeded_for);
		if (slot != NULL)
		{
			*slot = df_intern(df_item_path(item, dd_slice_of(pbuf, sizeof pbuf)));
		}
	}

	df_settings* cfg = df_setting();
	df_batch_metadata_seed* sd = &state.metadata_seed;

	state.title_mixed = seed_str_field(items, opening, dd_slice_of(state.block.title_buf, sizeof state.block.title_buf),
	                                   dd_slice_of(sd->title, sizeof sd->title), &cfg->set_title, DF_META_STR_TITLE);
	(void)seed_str_field(items, opening, dd_slice_of(state.block.comment_buf, sizeof state.block.comment_buf),
	                     dd_slice_of(sd->comment, sizeof sd->comment), &cfg->set_comment, DF_META_STR_COMMENT);
	(void)seed_str_field(items, opening, dd_slice_of(state.block.synopsis_buf, sizeof state.block.synopsis_buf),
	                     dd_slice_of(sd->synopsis, sizeof sd->synopsis), &cfg->set_synopsis, DF_META_STR_SYNOPSIS);
	(void)seed_str_field(items, opening, dd_slice_of(cfg->artist, sizeof cfg->artist),
	                     dd_slice_of(sd->artist, sizeof sd->artist), &cfg->set_artist, DF_META_STR_ARTIST);
	(void)seed_str_field(items, opening, dd_slice_of(cfg->caption, sizeof cfg->caption),
	                     dd_slice_of(sd->caption, sizeof sd->caption), &cfg->set_caption, DF_META_STR_CAPTION);
	(void)seed_str_field(items, opening, dd_slice_of(cfg->album, sizeof cfg->album),
	                     dd_slice_of(sd->album, sizeof sd->album), &cfg->set_album, DF_META_STR_ALBUM);
	(void)seed_str_field(items, opening, dd_slice_of(cfg->album_artist, sizeof cfg->album_artist),
	                     dd_slice_of(sd->album_artist, sizeof sd->album_artist), &cfg->set_album_artist,
	                     DF_META_STR_ALBUM_ARTIST);
	(void)seed_str_field(items, opening, dd_slice_of(cfg->genre, sizeof cfg->genre),
	                     dd_slice_of(sd->genre, sizeof sd->genre), &cfg->set_genre, DF_META_STR_GENRE);
	(void)seed_str_field(items, opening, dd_slice_of(cfg->tv_show, sizeof cfg->tv_show),
	                     dd_slice_of(sd->show, sizeof sd->show), &cfg->set_tv_show, DF_META_STR_SHOW);
	(void)seed_str_field(items, opening, dd_slice_of(cfg->copyright_notice, sizeof cfg->copyright_notice),
	                     dd_slice_of(sd->copyright_notice, sizeof sd->copyright_notice), &cfg->set_copyright_notice,
	                     DF_META_STR_COPY_NOTICE);
	(void)seed_str_field(items, opening, dd_slice_of(cfg->copyright_creator, sizeof cfg->copyright_creator),
	                     dd_slice_of(sd->copyright_creator, sizeof sd->copyright_creator), &cfg->set_copyright_creator,
	                     DF_META_STR_COPY_CREATOR);
	(void)seed_str_field(items, opening, dd_slice_of(cfg->copyright_source, sizeof cfg->copyright_source),
	                     dd_slice_of(sd->copyright_source, sizeof sd->copyright_source), &cfg->set_copyright_source,
	                     DF_META_STR_COPY_SOURCE);
	(void)seed_str_field(items, opening, dd_slice_of(cfg->copyright_credit, sizeof cfg->copyright_credit),
	                     dd_slice_of(sd->copyright_credit, sizeof sd->copyright_credit), &cfg->set_copyright_credit,
	                     DF_META_STR_COPY_CREDIT);
	(void)seed_str_field(items, opening, dd_slice_of(cfg->copyright_url, sizeof cfg->copyright_url),
	                     dd_slice_of(sd->copyright_url, sizeof sd->copyright_url), &cfg->set_copyright_url,
	                     DF_META_STR_COPY_URL);

	seed_i32_field(items, opening, &state.metadata_rating, &sd->rating, &cfg->set_rating, get_rating,
	               ID_BATCH_META_SET_RATING);
	seed_i32_field(items, opening, &state.metadata_year, &sd->year, &cfg->set_year, get_year, ID_BATCH_META_SET_YEAR);
	seed_i32_field(items, opening, &state.metadata_season, &sd->season, &cfg->set_season, get_season,
	               ID_BATCH_META_SET_SEASON);
	seed_xy16_field(items, opening, &state.metadata_episode, &sd->episode, &cfg->set_episode, get_episode,
	                ID_BATCH_META_SET_EPISODE);
	seed_xy16_field(items, opening, &state.metadata_track, &sd->track, &cfg->set_track, get_track,
	                ID_BATCH_META_SET_TRACK);
	seed_xy16_field(items, opening, &state.metadata_disk, &sd->disk, &cfg->set_disk, get_disk, ID_BATCH_META_SET_DISK);
	seed_date_field(items, opening, &state.metadata_date_original, &sd->date_original, &cfg->set_original,
	                DF_DATE_CONCEPT_ORIGINAL);
	seed_date_field(items, opening, &state.metadata_date_created, &sd->date_created, &cfg->set_created,
	                DF_DATE_CONCEPT_CREATED);
}

static void batch_sync_controls_from_state(const df_view_state* s)
{
	const df_settings* cfg = df_setting();
	const df_item_set* items = &s->selected;
	state.block.mode_switch.shown = (uint32_t)state.mode;

	/* Convert */
	(void)df_format_plural_named(DF_P_CONVERT_INFO_FMT, df_item_set_first_name(items), (int64_t)items->items.count, 0,
	                             0, dd_slice_of(state.block.conv_info_buf, sizeof state.block.conv_info_buf));
	(void)df_path_copy(dd_slice_of(state.block.conv_folder_buf, sizeof state.block.conv_folder_buf),
	                   df_cs(cfg->write_folder));
	uint32_t fmt = convert_format_index();
	state.block.conv_format_radio.value = fmt + 1u;
	state.block.conv_format_switch.shown = fmt;
	state.block.conv_limit_check.value = cfg->convert.limit_dimension ? UI_CHECK_ON : UI_CHECK_OFF;
	state.block.conv_max_side.value = (double)cfg->convert.max_side;
	ui_enable(&state.block.view, ID_BATCH_CONV_MAX_SIDE, cfg->convert.limit_dimension);
	state.block.conv_collision_radio.value = (uint32_t)cfg->convert.collision + 10u;
	state.block.conv_jpeg_quality.value = (double)cfg->convert.jpeg_quality;
	state.block.conv_jpeg_quality_number.value = (double)cfg->convert.jpeg_quality;
	state.block.conv_webp_quality.value = (double)cfg->convert.webp_quality;
	state.block.conv_webp_quality_number.value = (double)cfg->convert.webp_quality;
	state.block.conv_webp_lossless.value = cfg->convert.webp_lossless ? UI_CHECK_ON : UI_CHECK_OFF;
	state.block.conv_jxl_quality.value = (double)cfg->convert.jxl_quality;
	state.block.conv_jxl_quality_number.value = (double)cfg->convert.jxl_quality;
	state.block.conv_jxl_lossless.value = cfg->convert.jxl_lossless ? UI_CHECK_ON : UI_CHECK_OFF;
	state.block.conv_avif_quality.value = (double)cfg->convert.avif_quality;
	state.block.conv_avif_quality_number.value = (double)cfg->convert.avif_quality;
	state.block.conv_avif_lossless.value = cfg->convert.avif_lossless ? UI_CHECK_ON : UI_CHECK_OFF;
	ui_enable(&state.block.view, ID_BATCH_CONV_WEBP_QUALITY, !cfg->convert.webp_lossless);
	ui_enable(&state.block.view, ID_BATCH_CONV_WEBP_QUALITY_NUMBER, !cfg->convert.webp_lossless);
	ui_enable(&state.block.view, ID_BATCH_CONV_JXL_QUALITY, !cfg->convert.jxl_lossless);
	ui_enable(&state.block.view, ID_BATCH_CONV_JXL_QUALITY_NUMBER, !cfg->convert.jxl_lossless);
	ui_enable(&state.block.view, ID_BATCH_CONV_AVIF_QUALITY, !cfg->convert.avif_lossless);
	ui_enable(&state.block.view, ID_BATCH_CONV_AVIF_QUALITY_NUMBER, !cfg->convert.avif_lossless);

	/* Metadata */
	(void)df_format_plural_named(DF_P_EDIT_METADATA_FMT, df_item_set_first_name(items), (int64_t)items->items.count, 0,
	                             0, dd_slice_of(state.block.meta_info_buf, sizeof state.block.meta_info_buf));
	state.block.set_title.value = cfg->set_title ? UI_CHECK_ON : UI_CHECK_OFF;
	state.block.set_comment.value = cfg->set_comment ? UI_CHECK_ON : UI_CHECK_OFF;
	state.block.set_synopsis.value = cfg->set_synopsis ? UI_CHECK_ON : UI_CHECK_OFF;
	state.block.set_artist.value = cfg->set_artist ? UI_CHECK_ON : UI_CHECK_OFF;
	(void)df_text_copy(dd_slice_of(state.block.artist_buf, sizeof state.block.artist_buf), df_cs(cfg->artist));
	state.block.set_caption.value = cfg->set_caption ? UI_CHECK_ON : UI_CHECK_OFF;
	(void)df_text_copy(dd_slice_of(state.block.caption_buf, sizeof state.block.caption_buf), df_cs(cfg->caption));
	state.block.set_album.value = cfg->set_album ? UI_CHECK_ON : UI_CHECK_OFF;
	(void)df_text_copy(dd_slice_of(state.block.album_buf, sizeof state.block.album_buf), df_cs(cfg->album));
	state.block.set_album_artist.value = cfg->set_album_artist ? UI_CHECK_ON : UI_CHECK_OFF;
	(void)df_text_copy(dd_slice_of(state.block.album_artist_buf, sizeof state.block.album_artist_buf),
	                   df_cs(cfg->album_artist));
	state.block.set_genre.value = cfg->set_genre ? UI_CHECK_ON : UI_CHECK_OFF;
	(void)df_text_copy(dd_slice_of(state.block.genre_buf, sizeof state.block.genre_buf), df_cs(cfg->genre));
	state.block.set_tv_show.value = cfg->set_tv_show ? UI_CHECK_ON : UI_CHECK_OFF;
	(void)df_text_copy(dd_slice_of(state.block.tv_show_buf, sizeof state.block.tv_show_buf), df_cs(cfg->tv_show));
	state.block.set_rating.value = cfg->set_rating ? UI_CHECK_ON : UI_CHECK_OFF;
	state.block.rating_num.value = (double)state.metadata_rating;
	state.block.set_year.value = cfg->set_year ? UI_CHECK_ON : UI_CHECK_OFF;
	state.block.year_num.value = (double)state.metadata_year;
	state.block.set_original.value = cfg->set_original ? UI_CHECK_ON : UI_CHECK_OFF;
	(void)format_sys_date_time(state.metadata_date_original,
	                           dd_slice_of(state.block.original_buf, sizeof state.block.original_buf));
	(void)agreed_date_str(items, df_tt_prep(df_tt(DF_T_PROP_NAME_ORIGINAL)), DF_DATE_CONCEPT_ORIGINAL,
	                      dd_slice_of(state.block.original_cur_buf, sizeof state.block.original_cur_buf));
	state.block.set_created.value = cfg->set_created ? UI_CHECK_ON : UI_CHECK_OFF;
	(void)format_sys_date_time(state.metadata_date_created,
	                           dd_slice_of(state.block.created_buf, sizeof state.block.created_buf));
	(void)agreed_date_str(items, df_tt_prep(df_tt(DF_T_PROP_NAME_CREATED)), DF_DATE_CONCEPT_CREATED,
	                      dd_slice_of(state.block.created_cur_buf, sizeof state.block.created_cur_buf));
	(void)agreed_date_str(items, df_tt_prep(df_tt(DF_T_PROP_NAME_MODIFIED)), DF_DATE_CONCEPT_MODIFIED,
	                      dd_slice_of(state.block.modified_cur_buf, sizeof state.block.modified_cur_buf));
	state.block.set_episode.value = cfg->set_episode ? UI_CHECK_ON : UI_CHECK_OFF;
	state.block.episode_x.value = (double)state.metadata_episode.x;
	state.block.episode_y.value = (double)state.metadata_episode.y;
	state.block.set_season.value = cfg->set_season ? UI_CHECK_ON : UI_CHECK_OFF;
	state.block.season_num.value = (double)state.metadata_season;
	state.block.set_track.value = cfg->set_track ? UI_CHECK_ON : UI_CHECK_OFF;
	state.block.track_x.value = (double)state.metadata_track.x;
	state.block.track_y.value = (double)state.metadata_track.y;
	state.block.set_disk.value = cfg->set_disk ? UI_CHECK_ON : UI_CHECK_OFF;
	state.block.disk_x.value = (double)state.metadata_disk.x;
	state.block.disk_y.value = (double)state.metadata_disk.y;
	state.block.set_copy_notice.value = cfg->set_copyright_notice ? UI_CHECK_ON : UI_CHECK_OFF;
	(void)df_text_copy(dd_slice_of(state.block.copy_notice_buf, sizeof state.block.copy_notice_buf),
	                   df_cs(cfg->copyright_notice));
	state.block.set_copy_creator.value = cfg->set_copyright_creator ? UI_CHECK_ON : UI_CHECK_OFF;
	(void)df_text_copy(dd_slice_of(state.block.copy_creator_buf, sizeof state.block.copy_creator_buf),
	                   df_cs(cfg->copyright_creator));
	state.block.set_copy_source.value = cfg->set_copyright_source ? UI_CHECK_ON : UI_CHECK_OFF;
	(void)df_text_copy(dd_slice_of(state.block.copy_source_buf, sizeof state.block.copy_source_buf),
	                   df_cs(cfg->copyright_source));
	state.block.set_copy_credit.value = cfg->set_copyright_credit ? UI_CHECK_ON : UI_CHECK_OFF;
	(void)df_text_copy(dd_slice_of(state.block.copy_credit_buf, sizeof state.block.copy_credit_buf),
	                   df_cs(cfg->copyright_credit));
	state.block.set_copy_url.value = cfg->set_copyright_url ? UI_CHECK_ON : UI_CHECK_OFF;
	(void)df_text_copy(dd_slice_of(state.block.copy_url_buf, sizeof state.block.copy_url_buf),
	                   df_cs(cfg->copyright_url));

	/* Adjust date */
	(void)df_format_plural_named(DF_P_ADJUST_DATE_INFO_FMT, df_item_set_first_name(items), (int64_t)items->items.count,
	                             0, 0, dd_slice_of(state.block.date_info_buf, sizeof state.block.date_info_buf));
	(void)format_sys_date_time(state.new_start,
	                           dd_slice_of(state.block.date_start_buf, sizeof state.block.date_start_buf));
}

static void batch_sync_quality(uint32_t slider_id, uint32_t number_id, ui_slider_state* slider, ui_number_state* number,
                               int32_t value)
{
	slider->value = (double)value;
	number->value = (double)value;
	ui_update(&state.block.view, slider_id);
	ui_update(&state.block.view, number_id);
}

/* ---- Convert Planning & Describe ----------------------------------------------------------------------------- */

static dd_string path_name_part(dd_string path)
{
	for (size_t i = path.len; i > 0; --i)
	{
		if (path.p[i - 1] == '\\' || path.p[i - 1] == '/')
		{
			return (dd_string){path.p + i, path.len - i};
		}
	}
	return path;
}

static void convert_plan_failed(dd_status status)
{
	state.plan_valid = false;
	state.reviewing = false;
	df_array_clear(&state.convert_plan);
	(void)df_view_list_review_rows(&state.list, (df_list_row_view){NULL, 0});
	batch_bind_columns();
	(void)df_text_copy(dd_slice_of(state.list.status, sizeof state.list.status),
	                   df_tt(status == DD_LIMIT ? DF_T_ERROR_INVALID_PATH : DF_T_SCAN_FAILED));
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_STATUS | DF_VIEW_INVALID_COMMAND_STATE);
}

/* A plan can be described before the view has ever been activated. */
static void clear_row_names(void)
{
	if (state.row_names.stride == 0)
	{
		df_array_init(&state.row_names, sizeof(dd_string));
	}
	df_array_clear(&state.row_names);
}

static void describe_convert_plan(const df_view_state* s)
{
	const df_settings* cfg = df_setting();
	const df_item_set* items = &s->selected;

	df_array rows;
	df_array_init(&rows, sizeof(df_list_row));
	clear_row_names();
	if (df_array_reserve(&rows, state.convert_plan.count) != DD_OK ||
	    df_array_reserve(&state.row_names, state.convert_plan.count) != DD_OK)
	{
		df_array_free(&rows);
		convert_plan_failed(DD_NO_MEMORY);
		return;
	}

	static const uint32_t error_color = UINT32_C(0xFF2B1CE0);
	static const uint32_t resolved_color = UINT32_C(0xFFF2B752);

	int32_t order = 0;
	int32_t collisions = 0;
	dd_string ext = convert_extension();
	int32_t max_side = cfg->convert.limit_dimension ? cfg->convert.max_side : 0;

	for (size_t i = 0; i < state.convert_plan.count; ++i)
	{
		const df_convert_item_plan* entry = (const df_convert_item_plan*)df_array_at(&state.convert_plan, i);
		df_list_row* row = (df_list_row*)df_array_push(&rows);
		if (row == NULL)
		{
			break;
		}
		memset(row, 0, sizeof *row);

		(void)df_text_copy(dd_slice_of(row->col[0], sizeof row->col[0]), entry->source.path);
		(void)df_text_copy(dd_slice_of(row->col[1], sizeof row->col[1]), entry->destination);

		if (entry->collides)
		{
			++collisions;
		}

		if (entry->skipped)
		{
			(void)df_text_copy(dd_slice_of(row->col[2], sizeof row->col[2]), df_tt(DF_T_COLLISION_SKIP));
			row->text_color[2] = resolved_color;
		}
		else if (entry->renamed_to_avoid_collision)
		{
			(void)df_text_copy(dd_slice_of(row->col[2], sizeof row->col[2]), df_tt(DF_T_COLLISION_RENAME));
			row->text_color[2] = resolved_color;
		}
		else if (entry->collides)
		{
			bool replacing = cfg->convert.collision == DF_COLLISION_REPLACE;
			(void)df_text_copy(dd_slice_of(row->col[2], sizeof row->col[2]),
			                   df_tt(replacing ? DF_T_COLLISION_REPLACE : DF_T_COLLISION_EXISTS));
			row->text_color[2] = replacing ? resolved_color : error_color;
		}
		else if (entry->source.dimensions.width > 0 && entry->source.dimensions.height > 0)
		{
			ld_size sc = scale_dimensions(entry->source.dimensions, max_side);
			snprintf(row->col[2], sizeof row->col[2], "%" PRId32 "x%" PRId32 " %.*s", sc.width, sc.height, (int)ext.len,
			         (const char*)ext.p);
		}
		else
		{
			(void)df_text_copy(dd_slice_of(row->col[2], sizeof row->col[2]), ext);
		}

		row->work_index = order++;
		dd_string* rn = (dd_string*)df_array_push(&state.row_names);
		if (rn != NULL)
		{
			*rn = df_intern(path_name_part(entry->destination));
		}
	}

	const dd_status status = df_view_list_review_rows(&state.list,
	                                                  (df_list_row_view){(const df_list_row*)rows.p, rows.count});
	df_array_free(&rows);
	if (status != DD_OK || state.list.rows.count != state.convert_plan.count)
	{
		convert_plan_failed(DD_NO_MEMORY);
		return;
	}
	batch_bind_columns();

	char info_buf[DF_LINE_CAP];
	dd_string info = df_format_plural_named(DF_P_CONVERT_INFO_FMT, df_item_set_first_name(items),
	                                        (int64_t)items->items.count, 0, 0, dd_slice_of(info_buf, sizeof info_buf));
	if (collisions > 0)
	{
		char col_buf[256];
		dd_string col = df_format_collision_summary(cfg->convert.collision, collisions,
		                                            dd_slice_of(col_buf, sizeof col_buf));
		snprintf(state.list.status, sizeof state.list.status, "%.*s   %.*s", (int)info.len, (const char*)info.p,
		         (int)col.len, (const char*)col.p);
	}
	else
	{
		(void)df_text_copy(dd_slice_of(state.list.status, sizeof state.list.status), info);
	}

	batch_append_blocked_reason();
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_CONTROLLER | DF_VIEW_INVALID_STATUS |
	                         DF_VIEW_INVALID_COMMAND_STATE);
}

typedef struct df_convert_plan_task
{
	df_view_state* s;
	df_array sources; /* df_convert_source */
	dd_string write_folder;
	dd_string extension;
	df_collision_policy policy;
	uint64_t generation;
	df_array plan; /* df_convert_item_plan */
	dd_status status;
} df_convert_plan_task;

/* The plan of generation will not arrive: the view stops waiting for it. Plain data, so a release may post it. */
typedef struct df_convert_plan_lost_msg
{
	uint64_t generation;
} df_convert_plan_lost_msg;

static void convert_plan_lost_ui(dd_view_u8 payload)
{
	if (payload.len != sizeof(df_convert_plan_lost_msg))
	{
		return;
	}
	df_convert_plan_lost_msg msg;
	memcpy(&msg, payload.p, sizeof msg);
	if (msg.generation == state.plan_generation && state.reviewing)
	{
		convert_plan_failed(DD_CANCELLED);
	}
}

static void convert_plan_task_free(df_convert_plan_task* t)
{
	df_array_free(&t->sources);
	df_array_free(&t->plan);
	dd_free(df_alloc(), t, sizeof *t);
}

/* A plan that will not be made or shown: the view stops waiting for it. Any thread. */
static void convert_plan_release(void* block)
{
	df_convert_plan_task* t = (df_convert_plan_task*)block;
	const df_convert_plan_lost_msg msg = {.generation = t->generation};
	(void)df_ui_post(convert_plan_lost_ui, DF_PAYLOAD(msg));
	convert_plan_task_free(t);
}

static void convert_plan_done_ui(void* block)
{
	df_convert_plan_task* t = (df_convert_plan_task*)block;

	if (t->generation != state.plan_generation)
	{
		convert_plan_task_free(t);
		return;
	}

	if (t->status != DD_OK)
	{
		convert_plan_failed(t->status);
		convert_plan_task_free(t);
		return;
	}
	df_array_free(&state.convert_plan);
	state.convert_plan = t->plan;
	df_array_init(&t->plan, sizeof(df_convert_item_plan));
	state.plan_valid = true;
	state.reviewing = false;
	describe_convert_plan(t->s);

	convert_plan_task_free(t);
}

static void convert_plan_worker(void* block)
{
	df_convert_plan_task* t = (df_convert_plan_task*)block;

	t->status = df_plan_convert_outputs(t->write_folder,
	                                    (df_convert_source_view){(const df_convert_source*)t->sources.p,
	                                                             t->sources.count},
	                                    t->extension, t->policy, &t->plan);

	(void)df_ui_post_owned(convert_plan_done_ui, t, convert_plan_release);
}

static void refresh_convert(df_view_state* s)
{
	const df_settings* cfg = df_setting();
	++state.plan_generation;
	df_convert_plan_task* t = (df_convert_plan_task*)df_alloc()->alloc(df_alloc()->ctx, sizeof *t);
	if (t == NULL)
	{
		convert_plan_failed(DD_NO_MEMORY);
		return;
	}
	memset(t, 0, sizeof *t);
	t->s = s;
	df_array_init(&t->sources, sizeof(df_convert_source));
	df_array_init(&t->plan, sizeof(df_convert_item_plan));
	t->status = df_snapshot_convert_sources(&s->selected, &t->sources);
	t->write_folder = df_intern(df_cs(cfg->write_folder));
	t->extension = df_intern(convert_extension());
	if (t->status != DD_OK || t->extension.len == 0 || (cfg->write_folder[0] != 0 && t->write_folder.len == 0))
	{
		convert_plan_failed(t->status != DD_OK ? t->status : DD_NO_MEMORY);
		convert_plan_task_free(t);
		return;
	}
	t->policy = cfg->convert.collision;
	t->generation = state.plan_generation;

	state.plan_valid = false;
	state.reviewing = true;
	df_array_clear(&state.convert_plan);
	(void)df_text_copy(dd_slice_of(state.list.status, sizeof state.list.status), df_tt(DF_T_ANALYZING));

	/* Refused, the plan is released, and the view stops waiting for it. */
	if (df_async_post_owned(DF_QUEUE_WORK, convert_plan_worker, t, convert_plan_release) != DD_OK)
	{
		convert_plan_failed(DD_CANCELLED);
	}
}

static void refresh_metadata(const df_view_state* s)
{
	const df_settings* cfg = df_setting();
	const df_item_set* items = &s->selected;

	if (!df_date_is_valid(state.metadata_date_original))
	{
		state.metadata_date_original = sys_utc_now();
	}
	if (!df_date_is_valid(state.metadata_date_created))
	{
		state.metadata_date_created = sys_utc_now();
	}

	char field_text[DF_MESSAGE_CAP];
	field_text[0] = 0;

	static const struct
	{
		size_t flag_off;
		df_text_id label;
	} meta_labels[22] = {
		{offsetof(df_settings, set_title), DF_T_PROP_NAME_TITLE},
		{offsetof(df_settings, set_comment), DF_T_PROP_NAME_COMMENT},
		{offsetof(df_settings, set_synopsis), DF_T_PROP_NAME_SYNOPSIS},
		{offsetof(df_settings, set_rating), DF_T_PROP_NAME_RATING},
		{offsetof(df_settings, set_year), DF_T_PROP_NAME_YEAR},
		{offsetof(df_settings, set_original), DF_T_PROP_NAME_ORIGINAL},
		{offsetof(df_settings, set_created), DF_T_PROP_NAME_CREATED},
		{offsetof(df_settings, set_episode), DF_T_PROP_NAME_EPISODE},
		{offsetof(df_settings, set_season), DF_T_PROP_NAME_SEASON},
		{offsetof(df_settings, set_track), DF_T_PROP_NAME_TRACK},
		{offsetof(df_settings, set_disk), DF_T_PROP_NAME_DISK},
		{offsetof(df_settings, set_artist), DF_T_PROP_NAME_ARTIST},
		{offsetof(df_settings, set_caption), DF_T_PROP_NAME_DESCRIPTION},
		{offsetof(df_settings, set_album), DF_T_PROP_NAME_ALBUM},
		{offsetof(df_settings, set_album_artist), DF_T_ALBUM_ARTIST},
		{offsetof(df_settings, set_genre), DF_T_PROP_NAME_GENRE},
		{offsetof(df_settings, set_tv_show), DF_T_PROP_NAME_SHOW},
		{offsetof(df_settings, set_copyright_notice), DF_T_COPYRIGHT_NOTICE},
		{offsetof(df_settings, set_copyright_creator), DF_T_COPYRIGHT_CREATOR},
		{offsetof(df_settings, set_copyright_source), DF_T_COPYRIGHT_SOURCE},
		{offsetof(df_settings, set_copyright_credit), DF_T_COPYRIGHT_CREDIT},
		{offsetof(df_settings, set_copyright_url), DF_T_COPYRIGHT_URL},
	};

	const uint8_t* cfg_bytes = (const uint8_t*)cfg;
	for (size_t i = 0; i < 22; ++i)
	{
		bool set = *(const bool*)(cfg_bytes + meta_labels[i].flag_off);
		if (set)
		{
			if (field_text[0] != 0)
			{
				(void)df_text_append(dd_slice_of(field_text, sizeof field_text), df_cs(", "));
			}
			(void)df_text_append(dd_slice_of(field_text, sizeof field_text), df_tt(meta_labels[i].label));
		}
	}

	df_array rows;
	df_array_init(&rows, sizeof(df_list_row));
	(void)df_array_reserve(&rows, items->items.count);
	clear_row_names();

	static const uint32_t warning_color = UINT32_C(0xFFF2B752);
	int32_t order = 0;

	for (size_t i = 0; i < items->items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&items->items, i);
		df_list_row* row = (df_list_row*)df_array_push(&rows);
		if (row == NULL)
		{
			break;
		}
		memset(row, 0, sizeof *row);

		char pbuf[DF_PATH_CAP];
		dd_string item_path = df_item_path(item, dd_slice_of(pbuf, sizeof pbuf));
		(void)df_text_copy(dd_slice_of(row->col[0], sizeof row->col[0]), item_path);
		(void)df_text_copy(dd_slice_of(row->col[1], sizeof row->col[1]), df_cs(field_text));

		const df_item_metadata* md = df_item_metadata_of(item);
		const df_item_details* details = df_item_details_of(md);
		bool overwrites = md != NULL &&
		                  ((cfg->set_title && df_interned_text(md->title).len > 0) ||
		                   (cfg->set_comment && df_interned_text(details->comment).len > 0) ||
		                   (cfg->set_synopsis && df_interned_text(details->synopsis).len > 0) ||
		                   (cfg->set_rating && md->rating != 0) || (cfg->set_year && md->year != 0) ||
		                   (cfg->set_original && df_date_is_valid(df_date_pack_original(&md->dates))) ||
		                   (cfg->set_created && df_date_is_valid(df_date_pack_created(&md->dates))) ||
		                   (cfg->set_episode && (details->episode.x != 0 || details->episode.y != 0)) ||
		                   (cfg->set_season && details->season != 0) ||
		                   (cfg->set_track && (details->track.x != 0 || details->track.y != 0)) ||
		                   (cfg->set_disk && (details->disk.x != 0 || details->disk.y != 0)) ||
		                   (cfg->set_artist && df_interned_text(details->artist).len > 0) ||
		                   (cfg->set_caption && df_interned_text(md->description).len > 0) ||
		                   (cfg->set_album && df_interned_text(details->album).len > 0) ||
		                   (cfg->set_album_artist && df_interned_text(details->album_artist).len > 0) ||
		                   (cfg->set_genre && df_interned_text(details->genre).len > 0) ||
		                   (cfg->set_tv_show && df_interned_text(details->show).len > 0) ||
		                   (cfg->set_copyright_notice && df_interned_text(details->copyright_notice).len > 0) ||
		                   (cfg->set_copyright_creator && df_interned_text(details->copyright_creator).len > 0) ||
		                   (cfg->set_copyright_source && df_interned_text(details->copyright_source).len > 0) ||
		                   (cfg->set_copyright_credit && df_interned_text(details->copyright_credit).len > 0) ||
		                   (cfg->set_copyright_url && df_interned_text(details->copyright_url).len > 0));

		(void)df_text_copy(dd_slice_of(row->col[2], sizeof row->col[2]),
		                   df_tt(overwrites ? DF_T_COLLISION_REPLACE : DF_T_UPDATE));
		if (overwrites)
		{
			row->text_color[2] = warning_color;
		}
		row->work_index = order++;

		dd_string* rn = (dd_string*)df_array_push(&state.row_names);
		if (rn != NULL)
		{
			*rn = df_intern(item->name);
		}
	}

	(void)df_view_list_review_rows(&state.list, (df_list_row_view){(const df_list_row*)rows.p, rows.count});
	df_array_free(&rows);
	batch_bind_columns();

	(void)df_format_plural_named(DF_P_EDIT_METADATA_FMT, df_item_set_first_name(items), (int64_t)items->items.count, 0,
	                             0, dd_slice_of(state.list.status, sizeof state.list.status));
}

static void update_date_start(const df_view_state* s)
{
	const df_item_set* items = &s->selected;
	state.original_start = 0;

	for (size_t i = 0; i < items->items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&items->items, i);
		int64_t d = item->media_created;
		if (df_date_is_valid(d) && (!df_date_is_valid(state.original_start) || d < state.original_start))
		{
			state.original_start = d;
		}
	}

	if (!state.new_start_seeded)
	{
		state.new_start = df_date_is_valid(state.original_start) ? state.original_start : sys_utc_now();
		state.new_start_seeded = true;
	}
}

static void refresh_dates(const df_view_state* s)
{
	const df_item_set* items = &s->selected;
	update_date_start(s);

	df_array rows;
	df_array_init(&rows, sizeof(df_list_row));
	(void)df_array_reserve(&rows, items->items.count);
	clear_row_names();

	int32_t order = 0;
	for (size_t i = 0; i < items->items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&items->items, i);
		df_list_row* row = (df_list_row*)df_array_push(&rows);
		if (row == NULL)
		{
			break;
		}
		memset(row, 0, sizeof *row);

		int64_t original = item->media_created;
		int64_t adjusted = df_adjusted_item_date(original, state.new_start, state.original_start);

		char pbuf[DF_PATH_CAP];
		dd_string item_path = df_item_path(item, dd_slice_of(pbuf, sizeof pbuf));
		(void)df_text_copy(dd_slice_of(row->col[0], sizeof row->col[0]), item_path);
		(void)format_sys_date_time(original, dd_slice_of(row->col[1], sizeof row->col[1]));
		(void)format_sys_date_time(adjusted, dd_slice_of(row->col[2], sizeof row->col[2]));
		(void)df_text_copy(dd_slice_of(row->col[3], sizeof row->col[3]),
		                   df_adjust_date_source_name(df_item_metadata_of(item)));

		if (df_date_is_valid(original))
		{
			row->sort_keys[1] = original;
			row->has_sort_key[1] = true;
		}
		if (df_date_is_valid(adjusted))
		{
			row->sort_keys[2] = adjusted;
			row->has_sort_key[2] = true;
		}

		row->work_index = order++;

		dd_string* rn = (dd_string*)df_array_push(&state.row_names);
		if (rn != NULL)
		{
			*rn = df_intern(item->name);
		}
	}

	(void)df_view_list_review_rows(&state.list, (df_list_row_view){(const df_list_row*)rows.p, rows.count});
	df_array_free(&rows);
	batch_bind_columns();

	(void)df_format_plural_named(DF_P_ADJUST_DATE_INFO_FMT, df_item_set_first_name(items), (int64_t)items->items.count,
	                             0, 0, dd_slice_of(state.list.status, sizeof state.list.status));
}

static void batch_refresh_inner(df_view_state* s)
{
	if (state.list.processing_active)
	{
		return;
	}
	state.list.showing_results = false;

	if (state.mode == DF_BATCH_MODE_CONVERT)
	{
		batch_sync_controls_from_state(s);
		ui_update_view(&state.block.view);
		refresh_convert(s);
		df_frame_invalidate_view(DF_VIEW_INVALID_STATUS | DF_VIEW_INVALID_COMMAND_STATE);
		return;
	}

	if (state.mode == DF_BATCH_MODE_METADATA)
	{
		batch_seed_metadata_fields(s);
		batch_sync_controls_from_state(s);
		ui_update_view(&state.block.view);
		refresh_metadata(s);
	}
	else
	{
		update_date_start(s);
		batch_sync_controls_from_state(s);
		ui_update_view(&state.block.view);
		refresh_dates(s);
	}

	batch_append_blocked_reason();
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_CONTROLLER | DF_VIEW_INVALID_STATUS |
	                         DF_VIEW_INVALID_COMMAND_STATE);
}

/* ---- Run Progress & Completion ------------------------------------------------------------------------------- */

typedef struct df_batch_progress_msg
{
	uint64_t generation;
	size_t plan_index;
	size_t tried;
} df_batch_progress_msg;

static void batch_progress_ui(dd_view_u8 payload)
{
	if (payload.len != sizeof(df_batch_progress_msg))
	{
		return;
	}
	df_batch_progress_msg msg;
	memcpy(&msg, payload.p, sizeof msg);
	if (state.list.processing_active && state.list.processing_generation == msg.generation)
	{
		df_view_list_processing_work_item(&state.list, msg.plan_index, msg.tried);
	}
}

/* What a run reports when it ends. Made on the UI thread before the run is posted, so a run never lacks one to report
   through, and the run hands it to the UI thread as an owned post: refused or dropped, it still lets its files go and
   its list leave processing. */
typedef struct df_batch_finish_task
{
	df_view_state* s;
	uint64_t generation;
	df_detach_file_handles detach;
	bool detached; /* until the detach is ended */
	df_icon icon;
	char title[DF_LINE_CAP];
	df_array statuses;     /* df_item_status: reserved for every entry the run may report */
	df_array change_paths; /* dd_string (interned): reserved likewise */
	char fatal[DF_MESSAGE_CAP];
	char first_error[DF_MESSAGE_CAP];
} df_batch_finish_task;

/* A run of generation will report no more: its list leaves processing. Plain data, so a release may post it. */
typedef struct df_batch_lost_msg
{
	uint64_t generation;
} df_batch_lost_msg;

/* A run that will report nothing: the list leaves processing and drops its Processing status. UI thread. */
static void batch_leave_processing(void)
{
	df_view_list_end_processing(&state.list);
	state.list.status[0] = 0;
	df_frame_invalidate_view(DF_VIEW_INVALID_STATUS);
}

static void batch_lost_ui(dd_view_u8 payload)
{
	if (payload.len != sizeof(df_batch_lost_msg))
	{
		return;
	}
	df_batch_lost_msg msg;
	memcpy(&msg, payload.p, sizeof msg);
	if (state.list.processing_active && state.list.processing_generation == msg.generation)
	{
		batch_leave_processing();
	}
}

static void batch_finish_task_free(df_batch_finish_task* t)
{
	df_array_free(&t->statuses);
	df_array_free(&t->change_paths);
	dd_free(df_alloc(), t, sizeof *t);
}

/* A finish for count entries, its arrays reserved so the run's pushes never fail. Null when memory is refused. */
static df_batch_finish_task* batch_finish_task_create(df_view_state* s, df_icon icon, dd_string title, size_t count)
{
	df_batch_finish_task* t = (df_batch_finish_task*)df_alloc()->alloc(df_alloc()->ctx, sizeof *t);
	if (t == NULL)
	{
		return NULL;
	}
	memset(t, 0, sizeof *t);
	t->s = s;
	t->icon = icon;
	(void)df_text_copy(dd_slice_of(t->title, sizeof t->title), title);
	df_array_init(&t->statuses, sizeof(df_item_status));
	df_array_init(&t->change_paths, sizeof(dd_string));
	if (df_array_reserve(&t->statuses, count) != DD_OK || df_array_reserve(&t->change_paths, count) != DD_OK)
	{
		batch_finish_task_free(t);
		return NULL;
	}
	return t;
}

static void batch_finish_end_detach(df_batch_finish_task* t)
{
	if (t->detached)
	{
		t->detached = false;
		df_detach_file_handles_end(&t->detach);
	}
}

/* A finish that will not be shown: its files are let go and its list leaves processing. Any thread. */
static void batch_finish_release(void* block)
{
	df_batch_finish_task* t = (df_batch_finish_task*)block;
	batch_finish_end_detach(t);
	const df_batch_lost_msg msg = {.generation = t->generation};
	(void)df_ui_post(batch_lost_ui, DF_PAYLOAD(msg));
	batch_finish_task_free(t);
}

static void batch_finish_ui(void* block)
{
	df_batch_finish_task* t = (df_batch_finish_task*)block;

	if (t->change_paths.count > 0)
	{
		df_view_state_record_change(t->s, t->icon, df_cs(t->title),
		                            (dd_view_string){(const dd_string*)t->change_paths.p, t->change_paths.count});
	}

	batch_finish_end_detach(t);

	if (!state.list.processing_active || state.list.processing_generation != t->generation)
	{
		batch_finish_task_free(t);
		return;
	}

	df_view_list_end_processing(&state.list);

	if (t->fatal[0] != 0)
	{
		(void)df_text_copy(dd_slice_of(state.list.status, sizeof state.list.status), df_cs(t->fatal));
		df_frame_invalidate_view(DF_VIEW_INVALID_STATUS | DF_VIEW_INVALID_COMMAND_STATE);
		(void)df_dialog_message(DF_ICON_ERROR, df_cs(t->title), df_cs(t->fatal), NULL, NULL);
		batch_finish_task_free(t);
		return;
	}

	df_array outcomes;
	df_array_init(&outcomes, sizeof(df_view_operation_result));
	for (size_t i = 0; i < t->statuses.count; ++i)
	{
		df_view_operation_result* r = (df_view_operation_result*)df_array_push(&outcomes);
		if (r != NULL)
		{
			r->status = *(const df_item_status*)df_array_at(&t->statuses, i);
			r->name = (i < state.row_names.count) ? *(const dd_string*)df_array_at(&state.row_names, i)
			                                      : (dd_string){NULL, 0};
		}
	}

	char sum_buf[DF_LINE_CAP];
	dd_string sum = df_view_list_show_results(
		&state.list, (df_view_operation_result_view){(const df_view_operation_result*)outcomes.p, outcomes.count},
		dd_slice_of(sum_buf, sizeof sum_buf));
	(void)df_view_list_conclude_run(sum, df_cs(t->first_error), (dd_string){NULL, 0},
	                                dd_slice_of(state.list.status, sizeof state.list.status));
	df_array_free(&outcomes);

	batch_finish_task_free(t);
}

/* ---- Convert Run Worker -------------------------------------------------------------------------------------- */

typedef struct df_convert_request
{
	size_t plan_index;
	dd_string source;
	dd_string destination;
	dd_string xmp;
	bool replaces_existing;
	sys_file_info source_fi;
	sys_file_info destination_fi;
	int32_t max_side;
} df_convert_request;

typedef struct df_convert_run_task
{
	df_batch_finish_task* fin; /* the run's to fill and hand to the UI thread */
	struct df_index_state* item_index;
	const df_cancel* cancel;
	uint32_t cancel_gen;
	df_array requests; /* df_convert_request */
	df_file_encode_params params;
	dd_string write_folder;
} df_convert_run_task;

static void convert_run_free(df_convert_run_task* t)
{
	df_array_free(&t->requests);
	dd_free(df_alloc(), t, sizeof *t);
}

/* A run that will not start: its finish goes with it. Any thread. */
static void convert_run_release(void* block)
{
	df_convert_run_task* t = (df_convert_run_task*)block;
	batch_finish_release(t->fin);
	convert_run_free(t);
}

static void convert_run_worker(void* block)
{
	df_convert_run_task* t = (df_convert_run_task*)block;
	df_batch_finish_task* fin = t->fin;

	dd_error err = {0};
	if (sys_dir_create_chain(t->write_folder, &err) != DD_OK)
	{
		(void)df_format1(df_tt(DF_T_FAILED_TO_CREATE_FOLDER_FMT), t->write_folder,
		                 dd_slice_of(fin->fatal, sizeof fin->fatal));
	}
	else
	{
		df_files ff;
		df_files_init(&ff);
		bool wrote_anything = false;

		for (size_t i = 0; i < t->requests.count && !df_cancelled(t->cancel, t->cancel_gen); ++i)
		{
			const df_convert_request* req = (const df_convert_request*)df_array_at(&t->requests, i);
			size_t plan_index = req->plan_index;

			df_batch_progress_msg pmsg = {
				.generation = fin->generation,
				.plan_index = plan_index,
				.tried = i + 1,
			};
			/* plain data: a lost step is overtaken by the next one and the finish */
			(void)df_ui_post(batch_progress_ui, DF_PAYLOAD(pmsg));

			if (req->source_fi.kind != SYS_KIND_FILE ||
			    !df_unchanged_since_analysis(req->source, req->source_fi.modified, req->source_fi.size))
			{
				*(df_item_status*)df_array_at(&fin->statuses, plan_index) = DF_ITEM_FAIL;
				if (fin->first_error[0] == 0)
				{
					(void)df_text_copy(dd_slice_of(fin->first_error, sizeof fin->first_error),
					                   df_tt(DF_T_SYNC_ANALYSIS_CHANGED));
				}
				continue;
			}
			sys_file_info cur_fi;
			bool dest_exists = (sys_path_info(req->destination, &cur_fi, NULL) == DD_OK);
			if (dest_exists &&
			    (!req->replaces_existing || !df_unchanged_since_analysis(req->destination, req->destination_fi.modified,
			                                                             req->destination_fi.size)))
			{
				df_item_status* st_slot = (df_item_status*)df_array_at(&fin->statuses, plan_index);
				*st_slot = DF_ITEM_IGNORE;
				continue;
			}

			df_file_update_publish publish;
			memset(&publish, 0, sizeof publish);
			publish.fail_if_exists = !req->replaces_existing;
			publish.require_unchanged_destination = req->replaces_existing;
			publish.destination_attributes = req->destination_fi;

			df_image_edits img_edits;
			df_image_edits_init(&img_edits);
			if (req->max_side > 0)
			{
				img_edits.scale = (ld_size){req->max_side, req->max_side};
			}

			df_file_update_result res = df_files_update(&ff, req->source, req->destination, NULL, &img_edits,
			                                            &t->params, false, req->xmp, (dd_string){NULL, 0}, NULL,
			                                            &publish);

			df_item_status* st_slot = (df_item_status*)df_array_at(&fin->statuses, plan_index);
			if (df_file_op_result_success(&res.op))
			{
				*st_slot = DF_ITEM_SUCCESS;
				wrote_anything = true;
				dd_string* cp = (dd_string*)df_array_push(&fin->change_paths);
				if (cp != NULL)
				{
					*cp = req->destination;
				}
			}
			else
			{
				*st_slot = DF_ITEM_FAIL;
				if (fin->first_error[0] == 0)
				{
					(void)df_text_copy(dd_slice_of(fin->first_error, sizeof fin->first_error),
					                   dd_string_cstr(res.op.error_message));
				}
			}
			df_file_update_result_free(&res);
		}

		df_files_free(&ff);

		if (wrote_anything)
		{
			df_index_state_queue_validate_changed_folders(t->item_index, (dd_view_string){&t->write_folder, 1});
		}
	}

	convert_run_free(t);
	/* Refused, the finish is released: its files are let go and its list leaves processing. */
	(void)df_ui_post_owned(batch_finish_ui, fin, batch_finish_release);
}

static void run_convert(df_view_state* s)
{
	const df_settings* cfg = df_setting();
	int32_t max_side = cfg->convert.limit_dimension ? cfg->convert.max_side : 0;
	const size_t count = state.convert_plan.count;

	df_convert_run_task* t = (df_convert_run_task*)df_alloc()->alloc(df_alloc()->ctx, sizeof *t);
	if (t == NULL)
	{
		return;
	}
	memset(t, 0, sizeof *t);
	df_array_init(&t->requests, sizeof(df_convert_request));
	df_batch_finish_task* fin = batch_finish_task_create(s, DF_ICON_CONVERT, df_tt(DF_T_COMMAND_CONVERT_OR_RESIZE),
	                                                     count);
	if (fin == NULL || df_array_reserve(&t->requests, count) != DD_OK)
	{
		if (fin != NULL)
		{
			batch_finish_task_free(fin);
		}
		convert_run_free(t);
		return;
	}
	t->fin = fin;
	t->item_index = s->item_index;

	/* Reserved: every push below succeeds, so the statuses line up with the plan the worker indexes them by. */
	for (size_t i = 0; i < count; ++i)
	{
		const df_convert_item_plan* entry = (const df_convert_item_plan*)df_array_at(&state.convert_plan, i);
		df_item_status* st_slot = (df_item_status*)df_array_push(&fin->statuses);
		if (st_slot == NULL)
		{
			continue;
		}
		if (entry->skipped)
		{
			*st_slot = DF_ITEM_IGNORE;
			continue;
		}
		*st_slot = DF_ITEM_CANCEL;

		df_convert_request* req = (df_convert_request*)df_array_push(&t->requests);
		if (req != NULL)
		{
			req->plan_index = i;
			req->source = entry->source.path;
			req->destination = entry->destination;
			req->xmp = entry->source.xmp;
			req->replaces_existing = cfg->convert.collision == DF_COLLISION_REPLACE && entry->collides;
			req->source_fi = entry->source_fi;
			req->destination_fi = entry->destination_fi;
			req->max_side = max_side;
		}
	}

	t->params = df_file_encode_params_default();
	t->params.jpeg_save_quality = cfg->convert.jpeg_quality;
	t->params.webp_quality = cfg->convert.webp_quality;
	t->params.webp_lossless = cfg->convert.webp_lossless;
	t->params.jxl_quality = cfg->convert.jxl_quality;
	t->params.jxl_lossless = cfg->convert.jxl_lossless;
	t->params.avif_quality = cfg->convert.avif_quality;
	t->params.avif_lossless = cfg->convert.avif_lossless;
	t->params.reencode = true;
	t->write_folder = df_intern(df_cs(cfg->write_folder));

	uint64_t gen_before = state.list.processing_generation;
	df_detach_file_handles_begin(&fin->detach, s);
	fin->detached = true;
	if (state.list.processing_generation != gen_before)
	{
		batch_finish_end_detach(fin);
		batch_finish_task_free(fin);
		convert_run_free(t);
		return;
	}

	df_view_list_begin_processing(&state.list, t->requests.count);
	fin->generation = state.list.processing_generation;
	t->cancel = &state.list.processing_cancel;
	t->cancel_gen = df_cancel_current(t->cancel);
	(void)df_text_copy(dd_slice_of(state.list.status, sizeof state.list.status), df_tt(DF_T_PROCESSING));

	/* Refused, the run is released, letting its files go. */
	if (df_async_post_owned(DF_QUEUE_WORK, convert_run_worker, t, convert_run_release) != DD_OK)
	{
		batch_leave_processing();
	}
}

/* ---- Metadata / Date Updates Worker -------------------------------------------------------------------------- */

typedef struct df_update_request
{
	dd_string path; /* interned */
	dd_string xmp;  /* interned */
	bool has_date_original;
	int64_t date_original;
} df_update_request;

typedef struct df_updates_run_task
{
	df_batch_finish_task* fin; /* the run's to fill and hand to the UI thread */
	struct df_index_state* item_index;
	const df_cancel* cancel;
	uint32_t cancel_gen;
	df_array requests; /* df_update_request */
	df_metadata_edits edits;
} df_updates_run_task;

static void updates_run_free(df_updates_run_task* t)
{
	df_array_free(&t->requests);
	df_metadata_edits_free(&t->edits);
	dd_free(df_alloc(), t, sizeof *t);
}

/* A run that will not start: its finish goes with it. Any thread. */
static void updates_run_release(void* block)
{
	df_updates_run_task* t = (df_updates_run_task*)block;
	batch_finish_release(t->fin);
	updates_run_free(t);
}

static void updates_run_worker(void* block)
{
	df_updates_run_task* t = (df_updates_run_task*)block;
	df_batch_finish_task* fin = t->fin;

	df_files ff;
	df_files_init(&ff);
	df_file_encode_params params = df_file_encode_params_default();
	df_array written_folders;
	df_array_init(&written_folders, sizeof(dd_string));
	df_hash written_set;
	df_hash_init(&written_set);

	const bool has_date_original = t->edits.has_date_original;
	const int64_t date_original = t->edits.date_original;

	for (size_t i = 0; i < t->requests.count && !df_cancelled(t->cancel, t->cancel_gen); ++i)
	{
		df_batch_progress_msg pmsg = {
			.generation = fin->generation,
			.plan_index = i,
			.tried = i + 1,
		};
		/* plain data: a lost step is overtaken by the next one and the finish */
		(void)df_ui_post(batch_progress_ui, DF_PAYLOAD(pmsg));

		const df_update_request* req = (const df_update_request*)df_array_at(&t->requests, i);
		t->edits.has_date_original = req->has_date_original || has_date_original;
		t->edits.date_original = req->has_date_original ? req->date_original : date_original;

		df_file_update_result res = df_files_update(&ff, req->path, (dd_string){NULL, 0}, &t->edits, NULL, &params,
		                                            false, req->xmp, (dd_string){NULL, 0}, NULL, NULL);
		df_item_status st = df_file_op_result_success(&res.op) ? DF_ITEM_SUCCESS : DF_ITEM_FAIL;

		if (df_update_result_revalidates_folder(&res))
		{
			/* Folder of req->path */
			dd_string folder = req->path;
			for (size_t k = req->path.len; k > 0; --k)
			{
				if (req->path.p[k - 1] == '\\' || req->path.p[k - 1] == '/')
				{
					folder = df_intern((dd_string){req->path.p, k});
					break;
				}
			}
			uint64_t fkey = df_hash_string_nocase(folder);
			if (!df_hash_get(&written_set, fkey, NULL))
			{
				(void)df_hash_put(&written_set, fkey, 1);
				dd_string* fp = (dd_string*)df_array_push(&written_folders);
				if (fp != NULL)
				{
					*fp = folder;
				}
			}
		}

		if (st == DF_ITEM_FAIL && fin->first_error[0] == 0)
		{
			(void)df_text_copy(dd_slice_of(fin->first_error, sizeof fin->first_error),
			                   dd_string_cstr(res.op.error_message));
		}
		df_file_update_result_free(&res);

		df_item_status* st_slot = (df_item_status*)df_array_at(&fin->statuses, i);
		*st_slot = st;
		if (st == DF_ITEM_SUCCESS)
		{
			dd_string* cp = (dd_string*)df_array_push(&fin->change_paths);
			if (cp != NULL)
			{
				*cp = req->path;
			}
		}
	}

	df_files_free(&ff);

	if (written_folders.count > 0)
	{
		df_index_state_queue_validate_changed_folders(t->item_index,
		                                              (dd_view_string){(const dd_string*)written_folders.p,
		                                                               written_folders.count});
	}

	df_hash_free(&written_set);
	df_array_free(&written_folders);
	updates_run_free(t);
	/* Refused, the finish is released: its files are let go and its list leaves processing. */
	(void)df_ui_post_owned(batch_finish_ui, fin, batch_finish_release);
}

static void run_updates(df_view_state* s, df_icon icon, dd_string title, df_array* requests, df_metadata_edits* edits)
{
	df_updates_run_task* t = (df_updates_run_task*)df_alloc()->alloc(df_alloc()->ctx, sizeof *t);
	if (t == NULL)
	{
		df_array_free(requests);
		df_metadata_edits_free(edits);
		return;
	}
	memset(t, 0, sizeof *t);
	t->requests = *requests;
	df_array_init(requests, sizeof(df_update_request));
	t->edits = *edits;
	df_metadata_edits_init(edits);
	t->item_index = s->item_index;

	const size_t count = t->requests.count;
	df_batch_finish_task* fin = batch_finish_task_create(s, icon, title, count);
	if (fin == NULL)
	{
		updates_run_free(t);
		return;
	}
	t->fin = fin;
	/* Reserved: every push succeeds, so the worker finds a status for each request. */
	for (size_t i = 0; i < count; ++i)
	{
		df_item_status* st_slot = (df_item_status*)df_array_push(&fin->statuses);
		if (st_slot != NULL)
		{
			*st_slot = DF_ITEM_CANCEL;
		}
	}

	uint64_t gen_before = state.list.processing_generation;
	df_detach_file_handles_begin(&fin->detach, s);
	fin->detached = true;
	if (state.list.processing_generation != gen_before)
	{
		batch_finish_end_detach(fin);
		batch_finish_task_free(fin);
		updates_run_free(t);
		return;
	}

	df_view_list_begin_processing(&state.list, count);
	fin->generation = state.list.processing_generation;
	t->cancel = &state.list.processing_cancel;
	t->cancel_gen = df_cancel_current(t->cancel);
	(void)df_text_copy(dd_slice_of(state.list.status, sizeof state.list.status), df_tt(DF_T_PROCESSING));

	/* Refused, the run is released, letting its files go. */
	if (df_async_post_owned(DF_QUEUE_WORK, updates_run_worker, t, updates_run_release) != DD_OK)
	{
		batch_leave_processing();
	}
}

/* ---- Public API ---------------------------------------------------------------------------------------------- */

void df_batch_set_mode(df_batch_tool_mode value)
{
	state.mode = value;
	batch_bind_columns();
}

df_batch_tool_mode df_batch_mode(void)
{
	return state.mode;
}

void df_batch_focus_description_on_opening(void)
{
	state.focus_description = true;
}

void df_batch_new_start_for_tests(int64_t value)
{
	state.new_start = value;
	state.new_start_seeded = true;
}

df_batch_metadata_fields_shown df_batch_metadata_fields_for_tests(void)
{
	df_batch_metadata_fields_shown out;
	memset(&out, 0, sizeof out);
	(void)df_text_copy(dd_slice_of(out.title, sizeof out.title), df_cs(state.block.title_buf));
	(void)df_text_copy(dd_slice_of(out.comment, sizeof out.comment), df_cs(state.block.comment_buf));
	out.year = state.metadata_year;
	out.title_mixed = state.title_mixed;
	return out;
}

void df_batch_type_title_for_tests(df_view_state* s, dd_string text)
{
	(void)df_text_copy(dd_slice_of(state.block.title_buf, sizeof state.block.title_buf), text);
	df_setting()->set_title = !dd_string_eq(df_cs(state.block.title_buf), df_cs(state.metadata_seed.title));
	batch_refresh_inner(s);
}

dd_string df_batch_run_text(void)
{
	switch (state.mode)
	{
	case DF_BATCH_MODE_CONVERT: return df_tt(DF_T_COMMAND_CONVERT);
	case DF_BATCH_MODE_METADATA: return df_tt(DF_T_COMMAND_UPDATE_METADATA);
	case DF_BATCH_MODE_ADJUST_DATE: return df_tt(DF_T_COMMAND_ADJUST_DATE);
	}
	return df_tt(DF_T_COMMAND_CONVERT);
}

dd_string df_batch_run_blocked_reason(dd_slice_u8 out)
{
	if (out.len > 0)
	{
		out.p[0] = 0;
	}
	if (state.list.processing_active || state.list.rows.count == 0)
	{
		return (dd_string){out.p, 0};
	}
	if (state.list.showing_results)
	{
		return df_text_copy(out, df_tt(DF_T_RUN_NEEDS_REFRESH));
	}

	const df_settings* cfg = df_setting();

	if (state.mode == DF_BATCH_MODE_CONVERT)
	{
		if (!state.plan_valid)
		{
			return (dd_string){out.p, 0};
		}
		if (cfg->write_folder[0] == 0)
		{
			return df_text_copy(out, df_tt(DF_T_CONVERT_FOLDER_REQUIRED));
		}
		if (cfg->convert.limit_dimension && cfg->convert.max_side < 1)
		{
			return df_text_copy(out, df_tt(DF_T_CONVERT_DIMENSION_REQUIRED));
		}

		int32_t collisions = 0;
		int32_t skipped = 0;
		for (size_t i = 0; i < state.convert_plan.count; ++i)
		{
			const df_convert_item_plan* item = (const df_convert_item_plan*)df_array_at(&state.convert_plan, i);
			if (item->collides)
			{
				++collisions;
			}
			if (item->skipped)
			{
				++skipped;
			}
		}

		if (cfg->convert.collision == DF_COLLISION_BLOCK_RUN && collisions > 0)
		{
			return df_format_collision_summary(DF_COLLISION_BLOCK_RUN, collisions, out);
		}
		if (skipped == (int32_t)state.convert_plan.count)
		{
			return df_format_collision_summary(DF_COLLISION_SKIP, skipped, out);
		}
		return (dd_string){out.p, 0};
	}

	if (state.mode == DF_BATCH_MODE_METADATA)
	{
		df_metadata_edits* edits = &state.edits_scratch;
		batch_metadata_changes(edits);
		const bool any = df_metadata_edits_has_changes(edits);
		df_metadata_edits_free(edits);
		return any ? (dd_string){out.p, 0} : df_text_copy(out, df_tt(DF_T_METADATA_FIELDS_REQUIRED));
	}

	return df_date_is_valid(state.new_start) ? (dd_string){out.p, 0}
	                                         : df_text_copy(out, df_tt(DF_T_ADJUST_DATE_REQUIRED));
}

bool df_batch_can_run(void)
{
	if (state.list.processing_active || state.list.rows.count == 0)
	{
		return false;
	}
	if (state.mode == DF_BATCH_MODE_CONVERT && !state.plan_valid)
	{
		return false;
	}
	char buf[DF_LINE_CAP];
	return df_batch_run_blocked_reason(dd_slice_of(buf, sizeof buf)).len == 0;
}

bool df_batch_can_refresh(void)
{
	return !state.list.processing_active && state.list.showing_results;
}

void df_batch_refresh_encode_settings(df_view_state* s)
{
	if (state.list.processing_active)
	{
		return;
	}
	if (state.mode != DF_BATCH_MODE_CONVERT || state.list.showing_results || !state.plan_valid)
	{
		batch_refresh_inner(s);
		return;
	}
	describe_convert_plan(s);
}

void df_batch_run(df_view_state* s)
{
	if (!df_batch_can_run())
	{
		return;
	}

	if (state.mode == DF_BATCH_MODE_CONVERT)
	{
		run_convert(s);
		return;
	}

	const df_item_set* items = &s->selected;
	df_array requests;
	df_array_init(&requests, sizeof(df_update_request));

	if (state.mode == DF_BATCH_MODE_METADATA)
	{
		for (size_t i = 0; i < items->items.count; ++i)
		{
			const df_item* item = (const df_item*)df_array_at(&items->items, i);
			df_update_request* req = (df_update_request*)df_array_push(&requests);
			if (req != NULL)
			{
				char pbuf[DF_PATH_CAP];
				req->path = df_intern(df_item_path(item, dd_slice_of(pbuf, sizeof pbuf)));
				req->xmp = df_item_xmp(item);
				req->has_date_original = false;
				req->date_original = 0;
			}
		}
		df_metadata_edits* edits = &state.edits_scratch;
		batch_metadata_changes(edits);
		run_updates(s, DF_ICON_EDIT_METADATA, df_tt(DF_T_COMMAND_EDIT_METADATA), &requests, edits);
		return;
	}

	for (size_t i = 0; i < items->items.count; ++i)
	{
		const df_item* item = (const df_item*)df_array_at(&items->items, i);
		df_update_request* req = (df_update_request*)df_array_push(&requests);
		if (req != NULL)
		{
			char pbuf[DF_PATH_CAP];
			req->path = df_intern(df_item_path(item, dd_slice_of(pbuf, sizeof pbuf)));
			req->xmp = df_item_xmp(item);
			req->has_date_original = true;
			req->date_original = df_adjusted_item_date(item->media_created, state.new_start, state.original_start);
		}
	}
	df_metadata_edits* edits = &state.edits_scratch;
	df_metadata_edits_init(edits);
	run_updates(s, DF_ICON_TIME, df_tt(DF_T_COMMAND_ADJUST_DATE), &requests, edits);
}

/* ---- View Callbacks & Ops ------------------------------------------------------------------------------------ */

static uint32_t batch_view_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	if (df_frame_task_event(view, e, DF_VIEW_TYPE_BATCH))
	{
		return UI_DONE;
	}
	df_view_state* s = (df_view_state*)app;
	df_settings* cfg = df_setting();

	switch (e->type)
	{
	case UI_EV_OPENED:
		batch_refresh_inner(s);
		if (state.mode == DF_BATCH_MODE_METADATA && state.focus_description)
		{
			state.focus_description = false;
			(void)ui_focus(view, ID_BATCH_META_CAPTION);
		}
		return UI_DONE;

	case UI_EV_SELECT:
		if (e->id == ID_BATCH_CONV_FORMAT_RADIO && e->in.value >= 1 && e->in.value <= 5)
		{
			choose_convert_format_index((uint32_t)(e->in.value - 1));
			batch_refresh_inner(s);
			return UI_DONE;
		}
		if (e->id == ID_BATCH_CONV_COLLISION_RADIO && e->in.value >= 10 && e->in.value <= 13)
		{
			cfg->convert.collision = (df_collision_policy)(e->in.value - 10);
			batch_refresh_inner(s);
			return UI_DONE;
		}
		break;

	case UI_EV_TOGGLE:
		if (e->id == ID_BATCH_CONV_LIMIT_CHECK)
		{
			cfg->convert.limit_dimension = e->in.value != 0;
			ui_enable(view, ID_BATCH_CONV_MAX_SIDE, cfg->convert.limit_dimension);
			df_batch_refresh_encode_settings(s);
			return UI_DONE;
		}
		if (e->id == ID_BATCH_CONV_WEBP_LOSSLESS)
		{
			cfg->convert.webp_lossless = e->in.value != 0;
			ui_enable(view, ID_BATCH_CONV_WEBP_QUALITY, !cfg->convert.webp_lossless);
			ui_enable(view, ID_BATCH_CONV_WEBP_QUALITY_NUMBER, !cfg->convert.webp_lossless);
			df_batch_refresh_encode_settings(s);
			return UI_DONE;
		}
		if (e->id == ID_BATCH_CONV_JXL_LOSSLESS)
		{
			cfg->convert.jxl_lossless = e->in.value != 0;
			ui_enable(view, ID_BATCH_CONV_JXL_QUALITY, !cfg->convert.jxl_lossless);
			ui_enable(view, ID_BATCH_CONV_JXL_QUALITY_NUMBER, !cfg->convert.jxl_lossless);
			df_batch_refresh_encode_settings(s);
			return UI_DONE;
		}
		if (e->id == ID_BATCH_CONV_AVIF_LOSSLESS)
		{
			cfg->convert.avif_lossless = e->in.value != 0;
			ui_enable(view, ID_BATCH_CONV_AVIF_QUALITY, !cfg->convert.avif_lossless);
			ui_enable(view, ID_BATCH_CONV_AVIF_QUALITY_NUMBER, !cfg->convert.avif_lossless);
			df_batch_refresh_encode_settings(s);
			return UI_DONE;
		}
		if (e->id >= ID_BATCH_META_SET_TITLE && e->id <= ID_BATCH_META_SET_COPY_URL)
		{
			bool v = e->in.value != 0;
			switch (e->id)
			{
			case ID_BATCH_META_SET_TITLE: cfg->set_title = v; break;
			case ID_BATCH_META_SET_COMMENT: cfg->set_comment = v; break;
			case ID_BATCH_META_SET_SYNOPSIS: cfg->set_synopsis = v; break;
			case ID_BATCH_META_SET_ARTIST: cfg->set_artist = v; break;
			case ID_BATCH_META_SET_CAPTION: cfg->set_caption = v; break;
			case ID_BATCH_META_SET_ALBUM: cfg->set_album = v; break;
			case ID_BATCH_META_SET_ALBUM_ARTIST: cfg->set_album_artist = v; break;
			case ID_BATCH_META_SET_GENRE: cfg->set_genre = v; break;
			case ID_BATCH_META_SET_TV_SHOW: cfg->set_tv_show = v; break;
			case ID_BATCH_META_SET_RATING: cfg->set_rating = v; break;
			case ID_BATCH_META_SET_YEAR: cfg->set_year = v; break;
			case ID_BATCH_META_SET_ORIGINAL: cfg->set_original = v; break;
			case ID_BATCH_META_SET_CREATED: cfg->set_created = v; break;
			case ID_BATCH_META_SET_EPISODE: cfg->set_episode = v; break;
			case ID_BATCH_META_SET_SEASON: cfg->set_season = v; break;
			case ID_BATCH_META_SET_TRACK: cfg->set_track = v; break;
			case ID_BATCH_META_SET_DISK: cfg->set_disk = v; break;
			case ID_BATCH_META_SET_COPY_NOTICE: cfg->set_copyright_notice = v; break;
			case ID_BATCH_META_SET_COPY_CREATOR: cfg->set_copyright_creator = v; break;
			case ID_BATCH_META_SET_COPY_SOURCE: cfg->set_copyright_source = v; break;
			case ID_BATCH_META_SET_COPY_CREDIT: cfg->set_copyright_credit = v; break;
			case ID_BATCH_META_SET_COPY_URL: cfg->set_copyright_url = v; break;
			default: break;
			}
			batch_refresh_inner(s);
			return UI_DONE;
		}
		break;

	case UI_EV_CHANGE:
	case UI_EV_COMMIT:
		switch (e->id)
		{
		case ID_BATCH_CONV_FOLDER:
			/* A commit of the folder already set, as Enter and leaving the field send, keeps its plan. */
			if (e->type == UI_EV_COMMIT && dd_string_eq(e->in.text, df_cs(cfg->write_folder)))
			{
				return UI_DONE;
			}
			(void)df_path_copy(dd_slice_of(cfg->write_folder, sizeof cfg->write_folder), e->in.text);
			batch_refresh_inner(s);
			return UI_DONE;
		case ID_BATCH_CONV_MAX_SIDE:
			cfg->convert.max_side = (int32_t)e->in.number;
			df_batch_refresh_encode_settings(s);
			return UI_DONE;
		case ID_BATCH_CONV_JPEG_QUALITY:
		case ID_BATCH_CONV_JPEG_QUALITY_NUMBER:
			cfg->convert.jpeg_quality = (int32_t)e->in.number;
			batch_sync_quality(ID_BATCH_CONV_JPEG_QUALITY, ID_BATCH_CONV_JPEG_QUALITY_NUMBER,
			                   &state.block.conv_jpeg_quality, &state.block.conv_jpeg_quality_number,
			                   cfg->convert.jpeg_quality);
			df_batch_refresh_encode_settings(s);
			return UI_DONE;
		case ID_BATCH_CONV_WEBP_QUALITY:
		case ID_BATCH_CONV_WEBP_QUALITY_NUMBER:
			cfg->convert.webp_quality = (int32_t)e->in.number;
			batch_sync_quality(ID_BATCH_CONV_WEBP_QUALITY, ID_BATCH_CONV_WEBP_QUALITY_NUMBER,
			                   &state.block.conv_webp_quality, &state.block.conv_webp_quality_number,
			                   cfg->convert.webp_quality);
			df_batch_refresh_encode_settings(s);
			return UI_DONE;
		case ID_BATCH_CONV_JXL_QUALITY:
		case ID_BATCH_CONV_JXL_QUALITY_NUMBER:
			cfg->convert.jxl_quality = (int32_t)e->in.number;
			batch_sync_quality(ID_BATCH_CONV_JXL_QUALITY, ID_BATCH_CONV_JXL_QUALITY_NUMBER,
			                   &state.block.conv_jxl_quality, &state.block.conv_jxl_quality_number,
			                   cfg->convert.jxl_quality);
			df_batch_refresh_encode_settings(s);
			return UI_DONE;
		case ID_BATCH_CONV_AVIF_QUALITY:
		case ID_BATCH_CONV_AVIF_QUALITY_NUMBER:
			cfg->convert.avif_quality = (int32_t)e->in.number;
			batch_sync_quality(ID_BATCH_CONV_AVIF_QUALITY, ID_BATCH_CONV_AVIF_QUALITY_NUMBER,
			                   &state.block.conv_avif_quality, &state.block.conv_avif_quality_number,
			                   cfg->convert.avif_quality);
			df_batch_refresh_encode_settings(s);
			return UI_DONE;
		case ID_BATCH_META_TITLE:
			cfg->set_title = !dd_string_eq(e->in.text, df_cs(state.metadata_seed.title));
			batch_refresh_inner(s);
			return UI_DONE;
		case ID_BATCH_META_COMMENT:
			cfg->set_comment = !dd_string_eq(e->in.text, df_cs(state.metadata_seed.comment));
			batch_refresh_inner(s);
			return UI_DONE;
		case ID_BATCH_META_SYNOPSIS:
			cfg->set_synopsis = !dd_string_eq(e->in.text, df_cs(state.metadata_seed.synopsis));
			batch_refresh_inner(s);
			return UI_DONE;
		case ID_BATCH_META_ARTIST:
			(void)df_text_copy(dd_slice_of(cfg->artist, sizeof cfg->artist), e->in.text);
			cfg->set_artist = !dd_string_eq(e->in.text, df_cs(state.metadata_seed.artist));
			batch_refresh_inner(s);
			return UI_DONE;
		case ID_BATCH_META_CAPTION:
			(void)df_text_copy(dd_slice_of(cfg->caption, sizeof cfg->caption), e->in.text);
			cfg->set_caption = !dd_string_eq(e->in.text, df_cs(state.metadata_seed.caption));
			batch_refresh_inner(s);
			return UI_DONE;
		case ID_BATCH_META_ALBUM:
			(void)df_text_copy(dd_slice_of(cfg->album, sizeof cfg->album), e->in.text);
			cfg->set_album = !dd_string_eq(e->in.text, df_cs(state.metadata_seed.album));
			batch_refresh_inner(s);
			return UI_DONE;
		case ID_BATCH_META_ALBUM_ARTIST:
			(void)df_text_copy(dd_slice_of(cfg->album_artist, sizeof cfg->album_artist), e->in.text);
			cfg->set_album_artist = !dd_string_eq(e->in.text, df_cs(state.metadata_seed.album_artist));
			batch_refresh_inner(s);
			return UI_DONE;
		case ID_BATCH_META_GENRE:
			(void)df_text_copy(dd_slice_of(cfg->genre, sizeof cfg->genre), e->in.text);
			cfg->set_genre = !dd_string_eq(e->in.text, df_cs(state.metadata_seed.genre));
			batch_refresh_inner(s);
			return UI_DONE;
		case ID_BATCH_META_TV_SHOW:
			(void)df_text_copy(dd_slice_of(cfg->tv_show, sizeof cfg->tv_show), e->in.text);
			cfg->set_tv_show = !dd_string_eq(e->in.text, df_cs(state.metadata_seed.show));
			batch_refresh_inner(s);
			return UI_DONE;
		case ID_BATCH_META_RATING:
			state.metadata_rating = (int32_t)e->in.number;
			cfg->set_rating = state.metadata_rating != state.metadata_seed.rating;
			batch_refresh_inner(s);
			return UI_DONE;
		case ID_BATCH_META_YEAR:
			state.metadata_year = (int32_t)e->in.number;
			cfg->set_year = state.metadata_year != state.metadata_seed.year;
			batch_refresh_inner(s);
			return UI_DONE;
		case ID_BATCH_META_ORIGINAL:
		{
			txt_date parsed = {0};
			if (txt_date_parse(&parsed, e->in.text, df_words()))
			{
				state.metadata_date_original = (int64_t)parsed.intervals;
				cfg->set_original = state.metadata_date_original != state.metadata_seed.date_original;
				batch_refresh_inner(s);
			}
			return UI_DONE;
		}
		case ID_BATCH_META_CREATED:
		{
			txt_date parsed = {0};
			if (txt_date_parse(&parsed, e->in.text, df_words()))
			{
				state.metadata_date_created = (int64_t)parsed.intervals;
				cfg->set_created = state.metadata_date_created != state.metadata_seed.date_created;
				batch_refresh_inner(s);
			}
			return UI_DONE;
		}
		case ID_BATCH_META_EPISODE_X:
			state.metadata_episode.x = (int16_t)e->in.number;
			cfg->set_episode = (state.metadata_episode.x != state.metadata_seed.episode.x ||
			                    state.metadata_episode.y != state.metadata_seed.episode.y);
			batch_refresh_inner(s);
			return UI_DONE;
		case ID_BATCH_META_EPISODE_Y:
			state.metadata_episode.y = (int16_t)e->in.number;
			cfg->set_episode = (state.metadata_episode.x != state.metadata_seed.episode.x ||
			                    state.metadata_episode.y != state.metadata_seed.episode.y);
			batch_refresh_inner(s);
			return UI_DONE;
		case ID_BATCH_META_SEASON:
			state.metadata_season = (int32_t)e->in.number;
			cfg->set_season = state.metadata_season != state.metadata_seed.season;
			batch_refresh_inner(s);
			return UI_DONE;
		case ID_BATCH_META_TRACK_X:
			state.metadata_track.x = (int16_t)e->in.number;
			cfg->set_track = (state.metadata_track.x != state.metadata_seed.track.x ||
			                  state.metadata_track.y != state.metadata_seed.track.y);
			batch_refresh_inner(s);
			return UI_DONE;
		case ID_BATCH_META_TRACK_Y:
			state.metadata_track.y = (int16_t)e->in.number;
			cfg->set_track = (state.metadata_track.x != state.metadata_seed.track.x ||
			                  state.metadata_track.y != state.metadata_seed.track.y);
			batch_refresh_inner(s);
			return UI_DONE;
		case ID_BATCH_META_DISK_X:
			state.metadata_disk.x = (int16_t)e->in.number;
			cfg->set_disk = (state.metadata_disk.x != state.metadata_seed.disk.x ||
			                 state.metadata_disk.y != state.metadata_seed.disk.y);
			batch_refresh_inner(s);
			return UI_DONE;
		case ID_BATCH_META_DISK_Y:
			state.metadata_disk.y = (int16_t)e->in.number;
			cfg->set_disk = (state.metadata_disk.x != state.metadata_seed.disk.x ||
			                 state.metadata_disk.y != state.metadata_seed.disk.y);
			batch_refresh_inner(s);
			return UI_DONE;
		case ID_BATCH_META_COPY_NOTICE:
			(void)df_text_copy(dd_slice_of(cfg->copyright_notice, sizeof cfg->copyright_notice), e->in.text);
			cfg->set_copyright_notice = !dd_string_eq(e->in.text, df_cs(state.metadata_seed.copyright_notice));
			batch_refresh_inner(s);
			return UI_DONE;
		case ID_BATCH_META_COPY_CREATOR:
			(void)df_text_copy(dd_slice_of(cfg->copyright_creator, sizeof cfg->copyright_creator), e->in.text);
			cfg->set_copyright_creator = !dd_string_eq(e->in.text, df_cs(state.metadata_seed.copyright_creator));
			batch_refresh_inner(s);
			return UI_DONE;
		case ID_BATCH_META_COPY_SOURCE:
			(void)df_text_copy(dd_slice_of(cfg->copyright_source, sizeof cfg->copyright_source), e->in.text);
			cfg->set_copyright_source = !dd_string_eq(e->in.text, df_cs(state.metadata_seed.copyright_source));
			batch_refresh_inner(s);
			return UI_DONE;
		case ID_BATCH_META_COPY_CREDIT:
			(void)df_text_copy(dd_slice_of(cfg->copyright_credit, sizeof cfg->copyright_credit), e->in.text);
			cfg->set_copyright_credit = !dd_string_eq(e->in.text, df_cs(state.metadata_seed.copyright_credit));
			batch_refresh_inner(s);
			return UI_DONE;
		case ID_BATCH_META_COPY_URL:
			(void)df_text_copy(dd_slice_of(cfg->copyright_url, sizeof cfg->copyright_url), e->in.text);
			cfg->set_copyright_url = !dd_string_eq(e->in.text, df_cs(state.metadata_seed.copyright_url));
			batch_refresh_inner(s);
			return UI_DONE;
		case ID_BATCH_DATE_START:
		{
			txt_date parsed = {0};
			if (txt_date_parse(&parsed, e->in.text, df_words()))
			{
				state.new_start = (int64_t)parsed.intervals;
				state.new_start_seeded = true;
				batch_refresh_inner(s);
			}
			return UI_DONE;
		}
		default: break;
		}
		break;

	case UI_EV_PRESS:
		if (e->id == ID_BATCH_CONV_FOLDER_BROWSE)
		{
			const pf_file_dialog dlg = {
				.kind = PF_DIALOG_FOLDER,
				.window = DF_WINDOW_MAIN,
				.view = view,
				.token = DF_BATCH_BROWSE_TOKEN,
				.generation = view->generation,
				.title = df_tt(DF_T_DESTINATION_FOLDER),
				.folder = df_cs(cfg->write_folder),
			};
			(void)pf_file_dialog_show(&dlg);
			return UI_DONE;
		}
		break;

	case UI_Q_COMPLETIONS:
		if (e->id == ID_BATCH_META_GENRE)
		{
			uint32_t kinds = DF_GENRE_NONE;
			for (size_t i = 0; i < s->selected.items.count; ++i)
			{
				const df_item* item = (const df_item*)df_array_at(&s->selected.items, i);
				if (df_file_type_has_trait(item->ft, DF_FILE_TRAIT_MUSIC_METADATA))
				{
					kinds |= DF_GENRE_AUDIO;
				}
				if (df_file_type_has_trait(item->ft, DF_FILE_TRAIT_VIDEO_METADATA))
				{
					kinds |= DF_GENRE_VIDEO;
				}
				if (df_file_type_has_trait(item->ft, DF_FILE_TRAIT_PHOTO_METADATA))
				{
					kinds |= DF_GENRE_PHOTO;
				}
			}
			if (kinds == DF_GENRE_NONE)
			{
				kinds = DF_GENRE_ANY;
			}
			df_array genres;
			df_array_init(&genres, sizeof(dd_string));
			(void)df_known_genres(kinds, &genres);

			df_array distinct_genres;
			df_array_init(&distinct_genres, sizeof(dd_string));
			(void)df_index_state_distinct_genres(s->item_index, &distinct_genres);
			(void)df_add_translate_text((dd_view_string){(const dd_string*)distinct_genres.p, distinct_genres.count},
			                            df_cs("genre"), &genres);
			df_array_free(&distinct_genres);

			for (size_t i = 0; i < genres.count; ++i)
			{
				dd_string g = *(const dd_string*)df_array_at(&genres, i);
				size_t at = 0;
				if (e->in.text.len == 0 || txt_ifind(g, e->in.text, &at))
				{
					ui_choice c = {.text = g, .item = i + 1, .flags = UI_CHOICE_WHOLE};
					(void)ui_reply_choice(reply, &c);
				}
			}
			df_array_free(&genres);
			return UI_ANSWERED;
		}
		break;

	case UI_EV_POSTED:
		if (e->in.posted.token == DF_BATCH_BROWSE_TOKEN)
		{
			/* The payload is a packed paths block, never the path's text. */
			const pf_paths_block* picked_block = pf_paths_check(e->in.posted.payload);
			if (picked_block != NULL && (picked_block->flags & PF_PATHS_CANCELLED) == 0 &&
			    pf_paths_count(picked_block) > 0)
			{
				(void)df_path_copy(dd_slice_of(cfg->write_folder, sizeof cfg->write_folder),
				                   pf_paths_at(picked_block, 0));
				ui_update(view, ID_BATCH_CONV_FOLDER);
				batch_refresh_inner(s);
			}
			return UI_DONE;
		}
		break;

	default: break;
	}

	return df_view_list_handle_event(&state.list, e, reply);
}

static ui_view* batch_view_get(void)
{
	return &state.block.view;
}

static void batch_activate(df_view_state* s, ld_size extent)
{
	(void)extent;
	if (state.convert_plan.stride == 0)
	{
		df_array_init(&state.convert_plan, sizeof(df_convert_item_plan));
	}
	if (state.row_names.stride == 0)
	{
		df_array_init(&state.row_names, sizeof(dd_string));
	}
	if (state.metadata_seeded_for.stride == 0)
	{
		df_array_init(&state.metadata_seeded_for, sizeof(dd_string));
	}
	if (state.list.view == NULL)
	{
		df_view_list_init(&state.list, &state.block.view, ID_BATCH_TABLE, 3);
	}
	batch_bind_columns();
	df_view_list_activate(&state.list);
	batch_refresh_inner(s);
}

static void batch_deactivate(df_view_state* s)
{
	(void)s;
	df_view_list_deactivate(&state.list);
	(void)df_view_list_review_rows(&state.list, (df_list_row_view){NULL, 0});
	df_array_clear(&state.convert_plan);
	state.plan_valid = false;
	state.reviewing = false;
	++state.plan_generation;
	df_array_clear(&state.row_names);
	state.list.status[0] = 0;
	state.list.showing_results = false;
	state.original_start = 0;
	state.new_start = 0;
	state.new_start_seeded = false;
	state.metadata_seeded = false;
	df_array_clear(&state.metadata_seeded_for);
	state.title_mixed = false;
	state.focus_description = false;
}

static void batch_refresh_from_source(df_view_state* s)
{
	if (df_view_list_should_refresh_from_source(&state.list))
	{
		batch_refresh_inner(s);
	}
}

static bool batch_can_exit(df_view_state* s)
{
	(void)s;
	return !state.list.processing_active;
}

static void on_batch_confirm_exit_done(void* ctx, uint32_t button)
{
	df_view_state* s = (df_view_state*)ctx;
	if (button == DF_DIALOG_OK)
	{
		(void)df_view_list_cancel_processing(&state.list);
		df_view_state_set_view_mode(s, DF_VIEW_TYPE_ITEMS);
	}
}

static bool batch_confirm_exit(df_view_state* s)
{
	if (!state.list.processing_active)
	{
		return true;
	}
	df_view_list_confirm_exit_while_processing(&state.list, df_batch_run_text(), on_batch_confirm_exit_done, s);
	return false;
}

static void batch_exit(df_view_state* s)
{
	if (!batch_confirm_exit(s))
	{
		return;
	}
	df_view_state_set_view_mode(s, DF_VIEW_TYPE_ITEMS);
}

static void batch_cancel_operation(df_view_state* s)
{
	(void)s;
	(void)df_view_list_cancel_processing(&state.list);
}

static dd_string batch_operation_name(df_view_state* s)
{
	(void)s;
	return df_batch_run_text();
}

static dd_string batch_title(df_view_state* s)
{
	(void)s;
	dd_string app_name = df_cs("Diffractor");
	df_text_id tid = DF_T_COMMAND_ADJUST_DATE;
	if (state.mode == DF_BATCH_MODE_CONVERT)
	{
		tid = DF_T_COMMAND_CONVERT_OR_RESIZE;
	}
	else if (state.mode == DF_BATCH_MODE_METADATA)
	{
		tid = DF_T_COMMAND_EDIT_METADATA;
	}
	dd_string cmd = df_tt(tid);
	snprintf(state.title, sizeof state.title, "%.*s: %.*s", (int)app_name.len, (const char*)app_name.p, (int)cmd.len,
	         (const char*)cmd.p);
	return df_cs(state.title);
}

static dd_string batch_status(df_view_state* s)
{
	(void)s;
	return df_cs(state.list.status);
}

static df_view_list* batch_list(void)
{
	return &state.list;
}

static df_view_progress batch_progress(df_view_state* s)
{
	(void)s;
	return df_view_list_progress(&state.list);
}

static bool batch_reviewing(df_view_state* s)
{
	(void)s;
	return state.reviewing;
}

static const df_view_bars* batch_bars(df_view_state* s)
{
	(void)s;
	const df_bar_entry bottom[2] = {df_bar_cmd(DF_CMD_TOOL_REFRESH), df_bar_cmd(DF_CMD_TOOL_RUN)};
	state.bars = df_task_view_bars((df_bar_entry_view){bottom, 2});
	return &state.bars;
}

static const df_view_menu* batch_context_menu(df_view_state* s, ld_pointf at)
{
	(void)at;
	state.context_menu = df_view_default_context_menu(batch_bars(s));
	return &state.context_menu;
}

static void batch_reload(df_view_state* s)
{
	(void)s;
	df_view_list_reload(&state.list);
}

const df_view_ops df_view_batch_ops = {
	.type = DF_VIEW_TYPE_BATCH,
	.view = batch_view_get,
	.fn = batch_view_fn,
	.activate = batch_activate,
	.deactivate = batch_deactivate,
	.refresh = batch_refresh_inner,
	.refresh_from_source = batch_refresh_from_source,
	.reload = batch_reload,
	.can_exit = batch_can_exit,
	.confirm_exit = batch_confirm_exit,
	.exit = batch_exit,
	.cancel_operation = batch_cancel_operation,
	.operation_name = batch_operation_name,
	.title = batch_title,
	.status = batch_status,
	.progress = batch_progress,
	.list = batch_list,
	.reviewing = batch_reviewing,
	.bars = batch_bars,
	.context_menu = batch_context_menu,
};

void df_batch_reset(void)
{
	df_array_free(&state.convert_plan);
	df_array_init(&state.convert_plan, sizeof(df_convert_item_plan));
	df_array_free(&state.row_names);
	df_array_init(&state.row_names, sizeof(dd_string));
	df_array_free(&state.metadata_seeded_for);
	df_array_init(&state.metadata_seeded_for, sizeof(dd_string));
	df_view_list_free(&state.list);
	state.mode = DF_BATCH_MODE_CONVERT;
	state.plan_valid = false;
	state.reviewing = false;
	state.plan_generation = 0;
	state.original_start = 0;
	state.new_start = 0;
	state.new_start_seeded = false;
	state.metadata_seeded = false;
	state.title_mixed = false;
	state.focus_description = false;
	state.title[0] = 0;
}

df_view_list* df_batch_list_for_test(void)
{
	return &state.list;
}
