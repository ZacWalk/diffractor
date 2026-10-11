// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Property definitions and metadata types. Defines all displayable and searchable
// properties like camera, date, dimensions, rating, and their formatting.

#include "model_property.h"

#include "app_text.h"
#include "files.h"
#include "model_tags.h"

#include "libdesktop/sys/locale.h"
#include "libdesktop/text/case.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/number.h"
#include "libdesktop/text/strings.h"

#include <stdio.h>

_Static_assert(offsetof(df_item_metadata, dates) % _Alignof(uint64_t) == 0,
               "df_item_metadata's packed members must sit at aligned offsets");
_Static_assert(sizeof(df_item_details) == 28 * sizeof(df_interned) + 3 * sizeof(df_xy16) + 16,
               "df_item_details is interned by its bytes, so it must have no padding");
_Static_assert(_Alignof(df_item_details) <= DF_INTERN_ALIGN, "df_item_details is read in place");

const df_item_details* df_item_details_of(const df_item_metadata* md)
{
	static const df_item_details none = {0};
	const dd_string bytes = md != NULL ? df_interned_text(md->details) : df_string_empty();
	return bytes.len == sizeof none ? (const df_item_details*)bytes.p : &none;
}

void df_item_metadata_set_details(df_item_metadata* md, const df_item_details* details)
{
	static const df_item_details none = {0};
	md->details = memcmp(details, &none, sizeof none) == 0
	                  ? df_interned_empty()
	                  : df_interned_of(dd_string_make((const uint8_t*)details, sizeof *details));
}

/* ---- Property key table -------------------------------------------------------------------------------------- */

static const df_prop_key prop_key_none = {
	DF_PROP_NONE,        DF_ICON_STAR,       DD_STR(""),         DD_STR("null"),
	DF_T_PROP_NAME_NULL, DF_PROP_TYPE_INT32, DF_PROP_STYLE_NONE, 0,
};

/* In the exact order of model_property_ids.h. */
static const df_prop_key prop_keys[DF_PROP_KEY_COUNT] = {
	{DF_PROP_ALBUM, DF_ICON_STAR, DD_STR(""), DD_STR("album"), DF_T_PROP_NAME_ALBUM, DF_PROP_TYPE_STRING,
     DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE, DF_PRESENCE_ALBUM},
	{DF_PROP_SHOW, DF_ICON_STAR, DD_STR(""), DD_STR("show"), DF_T_PROP_NAME_SHOW, DF_PROP_TYPE_STRING,
     DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE, 0},
	{DF_PROP_SEASON, DF_ICON_STAR, DD_STR(""), DD_STR("season"), DF_T_PROP_NAME_SEASON, DF_PROP_TYPE_INT32,
     DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE, 0},
	{DF_PROP_EPISODE, DF_ICON_STAR, DD_STR(""), DD_STR("episode"), DF_T_PROP_NAME_EPISODE, DF_PROP_TYPE_INT_PAIR,
     DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE, 0},
	{DF_PROP_ARTIST, DF_ICON_PERSON, DD_STR(""), DD_STR("artist"), DF_T_PROP_NAME_ARTIST, DF_PROP_TYPE_STRING,
     DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE, DF_PRESENCE_ARTIST},
	{DF_PROP_ALBUM_ARTIST, DF_ICON_PERSON, DD_STR(""), DD_STR("album.artist"), DF_T_PROP_NAME_ALBUMARTIST,
     DF_PROP_TYPE_STRING, DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE,
     DF_PRESENCE_ARTIST},
	{DF_PROP_AUDIO_CODEC, DF_ICON_AUDIO, DD_STR(""), DD_STR("audio.codec"), DF_T_PROP_NAME_AUDIOCODEC,
     DF_PROP_TYPE_STRING, DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE,
     DF_PRESENCE_CODEC},
	{DF_PROP_BITRATE, DF_ICON_STAR, DD_STR(""), DD_STR("bitrate"), DF_T_PROP_NAME_BITRATE, DF_PROP_TYPE_STRING,
     DF_PROP_STYLE_FUZZY_SEARCH | DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE, 0},
	{DF_PROP_CAMERA_MANUFACTURER, DF_ICON_CAMERA, DD_STR(""), DD_STR("camera.manufacturer"),
     DF_T_PROP_NAME_CAMERAMANUFACTURER, DF_PROP_TYPE_STRING,
     DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE, DF_PRESENCE_CAMERA},
	{DF_PROP_CAMERA_MODEL, DF_ICON_CAMERA, DD_STR(""), DD_STR("camera"), DF_T_PROP_NAME_CAMERA, DF_PROP_TYPE_STRING,
     DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE, DF_PRESENCE_CAMERA},
	{DF_PROP_AUDIO_CHANNELS, DF_ICON_STAR, DD_STR(""), DD_STR("audio.channels"), DF_T_PROP_NAME_CHANNELS,
     DF_PROP_TYPE_INT32, DF_PROP_STYLE_SORTABLE, DF_PRESENCE_AUDIO_CODEC},
	{DF_PROP_AUDIO_SAMPLE_RATE, DF_ICON_STAR, DD_STR(""), DD_STR("audio.sample.rate"), DF_T_PROP_NAME_SAMPLERATE,
     DF_PROP_TYPE_INT32, DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE,
     DF_PRESENCE_AUDIO_CODEC},
	{DF_PROP_AUDIO_SAMPLE_RATE_FULL, DF_ICON_STAR, DD_STR(""), DD_STR("audio.sample.rate.full"),
     DF_T_PROP_NAME_SAMPLERATE, DF_PROP_TYPE_INT32, DF_PROP_STYLE_NONE, DF_PRESENCE_AUDIO_CODEC},
	{DF_PROP_AUDIO_SAMPLE_TYPE, DF_ICON_STAR, DD_STR(""), DD_STR("audio.sample.type"), DF_T_PROP_NAME_SAMPLETYPE,
     DF_PROP_TYPE_INT32, DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE,
     DF_PRESENCE_AUDIO_CODEC},
	{DF_PROP_LOCATION_PLACE, DF_ICON_WORLD, DD_STR(""), DD_STR("place"), DF_T_PROP_NAME_PLACE, DF_PROP_TYPE_STRING,
     DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE, DF_PRESENCE_LOCATION},
	{DF_PROP_COMMENT, DF_ICON_STAR, DD_STR(""), DD_STR("comment"), DF_T_PROP_NAME_COMMENT, DF_PROP_TYPE_STRING,
     DF_PROP_STYLE_NONE, DF_PRESENCE_TEXT},
	{DF_PROP_DESCRIPTION, DF_ICON_STAR, DD_STR(""), DD_STR("description"), DF_T_PROP_NAME_DESCRIPTION,
     DF_PROP_TYPE_STRING, DF_PROP_STYLE_NONE, DF_PRESENCE_TEXT},
	{DF_PROP_COMPOSER, DF_ICON_STAR, DD_STR(""), DD_STR("composer"), DF_T_PROP_NAME_COMPOSER, DF_PROP_TYPE_STRING,
     DF_PROP_STYLE_SORTABLE, DF_PRESENCE_ARTIST},
	{DF_PROP_COPYRIGHT_CREDIT, DF_ICON_COPYRIGHT, DD_STR(""), DD_STR("copyright.credit"),
     DF_T_PROP_NAME_COPYRIGHTCREDIT, DF_PROP_TYPE_STRING,
     DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE, DF_PRESENCE_CREDIT},
	{DF_PROP_COPYRIGHT_SOURCE, DF_ICON_COPYRIGHT, DD_STR(""), DD_STR("copyright.source"),
     DF_T_PROP_NAME_COPYRIGHTSOURCE, DF_PROP_TYPE_STRING,
     DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE, DF_PRESENCE_CREDIT},
	{DF_PROP_COPYRIGHT_CREATOR, DF_ICON_COPYRIGHT, DD_STR(""), DD_STR("copyright.creator"),
     DF_T_PROP_NAME_COPYRIGHTCREATOR, DF_PROP_TYPE_STRING,
     DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE, DF_PRESENCE_CREDIT},
	{DF_PROP_COPYRIGHT_NOTICE, DF_ICON_COPYRIGHT, DD_STR(""), DD_STR("copyright.notice"),
     DF_T_PROP_NAME_COPYRIGHTNOTICE, DF_PROP_TYPE_STRING,
     DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE, DF_PRESENCE_CREDIT},
	{DF_PROP_COPYRIGHT_URL, DF_ICON_COPYRIGHT, DD_STR(""), DD_STR("copyright.url"), DF_T_PROP_NAME_COPYRIGHTURL,
     DF_PROP_TYPE_STRING, DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE,
     DF_PRESENCE_CREDIT},
	{DF_PROP_LOCATION_COUNTRY, DF_ICON_WORLD, DD_STR(""), DD_STR("country"), DF_T_PROP_NAME_COUNTRY,
     DF_PROP_TYPE_STRING, DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE,
     DF_PRESENCE_LOCATION},
	{DF_PROP_CREATED_EXIF, DF_ICON_TIME, DD_STR(""), DD_STR("original"), DF_T_PROP_NAME_ORIGINAL, DF_PROP_TYPE_DATE,
     DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE, DF_PRESENCE_CREATED},
	{DF_PROP_CREATED_DIGITIZED, DF_ICON_TIME, DD_STR(""), DD_STR("digitized"), DF_T_PROP_NAME_DIGITIZED,
     DF_PROP_TYPE_DATE, DF_PROP_STYLE_NONE, DF_PRESENCE_CREATED},
	{DF_PROP_CREATED_UTC, DF_ICON_TIME, DD_STR(""), DD_STR("created"), DF_T_PROP_NAME_CREATED, DF_PROP_TYPE_DATE,
     DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE, DF_PRESENCE_CREATED},
	{DF_PROP_DATES_PACKED, DF_ICON_TIME, DD_STR(""), DD_STR("date.pack"), DF_T_PROP_NAME_CREATED, DF_PROP_TYPE_DATE,
     DF_PROP_STYLE_NONE, DF_PRESENCE_CREATED},
	{DF_PROP_DISK_NUM, DF_ICON_STAR, DD_STR(""), DD_STR("disk"), DF_T_PROP_NAME_DISK, DF_PROP_TYPE_INT_PAIR,
     DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE, 0},
	{DF_PROP_DIMENSIONS, DF_ICON_STAR, DD_STR(""), DD_STR("dimensions"), DF_T_PROP_NAME_DIMENSIONS,
     DF_PROP_TYPE_INT_PAIR, DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE, 0},
	{DF_PROP_DURATION, DF_ICON_TIME, DD_STR(""), DD_STR("duration"), DF_T_PROP_NAME_DURATION, DF_PROP_TYPE_INT32,
     DF_PROP_STYLE_FUZZY_SEARCH | DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE,
     DF_PRESENCE_DURATION},
	{DF_PROP_ENCODER, DF_ICON_STAR, DD_STR(""), DD_STR("encoder"), DF_T_PROP_NAME_ENCODER, DF_PROP_TYPE_STRING,
     DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE, 0},
	{DF_PROP_ENCODING_TOOL, DF_ICON_STAR, DD_STR(""), DD_STR("encoding.tool"), DF_T_PROP_NAME_ENCODINGTOOL,
     DF_PROP_TYPE_STRING, DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE, 0},
	{DF_PROP_EXPOSURE_TIME, DF_ICON_CAMERA, DD_STR(""), DD_STR("exposure"), DF_T_PROP_NAME_EXPOSURE,
     DF_PROP_TYPE_FLOAT32,
     DF_PROP_STYLE_FUZZY_SEARCH | DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE,
     DF_PRESENCE_CAMERA_SETTINGS},
	{DF_PROP_F_NUMBER, DF_ICON_STAR, DD_STR(""), DD_STR("fnumber"), DF_T_PROP_NAME_FNUMBER, DF_PROP_TYPE_FLOAT32,
     DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE, DF_PRESENCE_CAMERA_SETTINGS},
	{DF_PROP_FOCAL_LENGTH, DF_ICON_STAR, DD_STR(""), DD_STR("focal.length"), DF_T_PROP_NAME_FOCALLENGTH,
     DF_PROP_TYPE_FLOAT32,
     DF_PROP_STYLE_FUZZY_SEARCH | DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE,
     DF_PRESENCE_CAMERA_SETTINGS},
	{DF_PROP_FOCAL_LENGTH_35MM_EQUIVALENT, DF_ICON_STAR, DD_STR(""), DD_STR("focal.length.35mm.equivalent"),
     DF_T_PROP_NAME_35MMEQUIVALENT, DF_PROP_TYPE_INT32, DF_PROP_STYLE_NONE, DF_PRESENCE_CAMERA_SETTINGS},
	{DF_PROP_PIXEL_FORMAT, DF_ICON_STAR, DD_STR(""), DD_STR("pixel.format"), DF_T_PROP_NAME_PIXELFORMAT,
     DF_PROP_TYPE_STRING, DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE, 0},
	{DF_PROP_GENRE, DF_ICON_STAR, DD_STR(""), DD_STR("genre"), DF_T_PROP_NAME_GENRE, DF_PROP_TYPE_STRING,
     DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE, DF_PRESENCE_GENRE},
	{DF_PROP_ISO_SPEED, DF_ICON_STAR, DD_STR(""), DD_STR("iso"), DF_T_PROP_NAME_ISO, DF_PROP_TYPE_INT32,
     DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE, DF_PRESENCE_CAMERA_SETTINGS},
	{DF_PROP_LATITUDE, DF_ICON_WORLD, DD_STR(""), DD_STR("latitude"), DF_T_PROP_NAME_LATITUDE, DF_PROP_TYPE_FLOAT32,
     DF_PROP_STYLE_NONE, DF_PRESENCE_LOCATION},
	{DF_PROP_ALTITUDE, DF_ICON_WORLD, DD_STR(""), DD_STR("altitude"), DF_T_PROP_NAME_ALTITUDE, DF_PROP_TYPE_FLOAT32,
     DF_PROP_STYLE_NONE, DF_PRESENCE_LOCATION},
	{DF_PROP_GPS_SPEED, DF_ICON_WORLD, DD_STR(""), DD_STR("gps.speed"), DF_T_PROP_NAME_GPS_SPEED, DF_PROP_TYPE_FLOAT32,
     DF_PROP_STYLE_NONE, DF_PRESENCE_LOCATION},
	{DF_PROP_LENS, DF_ICON_CAMERA, DD_STR(""), DD_STR("lens"), DF_T_PROP_NAME_LENS, DF_PROP_TYPE_STRING,
     DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE, DF_PRESENCE_CAMERA},
	{DF_PROP_LONGITUDE, DF_ICON_WORLD, DD_STR(""), DD_STR("longitude"), DF_T_PROP_NAME_LONGITUDE, DF_PROP_TYPE_FLOAT32,
     DF_PROP_STYLE_NONE, DF_PRESENCE_LOCATION},
	{DF_PROP_MEDIA_CATEGORY, DF_ICON_STAR, DD_STR(""), DD_STR("media.category"), DF_T_PROP_NAME_MEDIACATEGORY,
     DF_PROP_TYPE_INT32, DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE, 0},
	{DF_PROP_MEGAPIXELS, DF_ICON_STAR, DD_STR(""), DD_STR("megapixels"), DF_T_PROP_NAME_MEGAPIXELS,
     DF_PROP_TYPE_FLOAT32,
     DF_PROP_STYLE_FUZZY_SEARCH | DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE, 0},
	{DF_PROP_MODIFIED, DF_ICON_TIME, DD_STR(""), DD_STR("modified"), DF_T_PROP_NAME_MODIFIED, DF_PROP_TYPE_DATE,
     DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE, 0},
	{DF_PROP_ORIENTATION, DF_ICON_STAR, DD_STR(""), DD_STR("orientation"), DF_T_PROP_NAME_ORIENTATION,
     DF_PROP_TYPE_INT32, DF_PROP_STYLE_NONE, DF_PRESENCE_CAMERA_SETTINGS},
	{DF_PROP_PUBLISHER, DF_ICON_STAR, DD_STR(""), DD_STR("publisher"), DF_T_PROP_NAME_PUBLISHER, DF_PROP_TYPE_STRING,
     DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE, DF_PRESENCE_ARTIST},
	{DF_PROP_PERFORMER, DF_ICON_STAR, DD_STR(""), DD_STR("performer"), DF_T_PROP_NAME_PERFORMER, DF_PROP_TYPE_STRING,
     DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE, DF_PRESENCE_ARTIST},
	{DF_PROP_RATING, DF_ICON_STAR, DD_STR(""), DD_STR("rating"), DF_T_PROP_NAME_RATING, DF_PROP_TYPE_INT32,
     DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE, DF_PRESENCE_RATING_LABEL},
	{DF_PROP_FILE_SIZE, DF_ICON_STAR, DD_STR(""), DD_STR("size"), DF_T_PROP_NAME_SIZE, DF_PROP_TYPE_SIZE,
     DF_PROP_STYLE_FUZZY_SEARCH | DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE, 0},
	{DF_PROP_LOCATION_STATE, DF_ICON_WORLD, DD_STR(""), DD_STR("state"), DF_T_PROP_NAME_STATE, DF_PROP_TYPE_STRING,
     DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE, DF_PRESENCE_LOCATION},
	{DF_PROP_STREAMS, DF_ICON_STAR, DD_STR(""), DD_STR("streams"), DF_T_PROP_NAME_STREAMS, DF_PROP_TYPE_INT32,
     DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE, 0},
	{DF_PROP_SYNOPSIS, DF_ICON_STAR, DD_STR(""), DD_STR("synopsis"), DF_T_PROP_NAME_SYNOPSIS, DF_PROP_TYPE_STRING,
     DF_PROP_STYLE_NONE, DF_PRESENCE_TEXT},
	{DF_PROP_TAG, DF_ICON_TAG, DD_STR(""), DD_STR("tag"), DF_T_PROP_NAME_TAG, DF_PROP_TYPE_STRING,
     DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_MULTI_VALUE | DF_PROP_STYLE_AUTO_COMPLETE, DF_PRESENCE_TAG},
	{DF_PROP_TITLE, DF_ICON_STAR, DD_STR(""), DD_STR("title"), DF_T_PROP_NAME_TITLE, DF_PROP_TYPE_STRING,
     DF_PROP_STYLE_SORTABLE, DF_PRESENCE_TEXT},
	{DF_PROP_TRACK_NUM, DF_ICON_STAR, DD_STR(""), DD_STR("track"), DF_T_PROP_NAME_TRACK, DF_PROP_TYPE_INT_PAIR,
     DF_PROP_STYLE_SORTABLE, 0},
	{DF_PROP_VIDEO_CODEC, DF_ICON_VIDEO, DD_STR(""), DD_STR("video.codec"), DF_T_PROP_NAME_VIDEOCODEC,
     DF_PROP_TYPE_STRING, DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE,
     DF_PRESENCE_CODEC},
	{DF_PROP_YEAR, DF_ICON_TIME, DD_STR(""), DD_STR("year"), DF_T_PROP_NAME_YEAR, DF_PROP_TYPE_INT32,
     DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE, DF_PRESENCE_YEAR},
	{DF_PROP_UNIQUE_ID, DF_ICON_STAR, DD_STR(""), DD_STR("id"), DF_T_PROP_NAME_ID, DF_PROP_TYPE_STRING,
     DF_PROP_STYLE_NONE, 0},
	{DF_PROP_FILE_NAME, DF_ICON_STAR, DD_STR(""), DD_STR("file.name"), DF_T_PROP_NAME_FILENAME, DF_PROP_TYPE_STRING,
     DF_PROP_STYLE_NONE, 0},
	{DF_PROP_RAW_FILE_NAME, DF_ICON_STAR, DD_STR(""), DD_STR("raw.file"), DF_T_PROP_NAME_RAWFILE, DF_PROP_TYPE_STRING,
     DF_PROP_STYLE_NONE, 0},
	{DF_PROP_SYSTEM, DF_ICON_STAR, DD_STR(""), DD_STR("system"), DF_T_PROP_NAME_SYSTEM, DF_PROP_TYPE_STRING,
     DF_PROP_STYLE_NONE, DF_PRESENCE_GAME},
	{DF_PROP_GAME, DF_ICON_STAR, DD_STR(""), DD_STR("game"), DF_T_PROP_NAME_GAME, DF_PROP_TYPE_STRING,
     DF_PROP_STYLE_NONE, DF_PRESENCE_GAME},
	{DF_PROP_CRC32C, DF_ICON_STAR, DD_STR(""), DD_STR("crc32c"), DF_TEXT_EMPTY, DF_PROP_TYPE_INT32, DF_PROP_STYLE_NONE,
     DF_PRESENCE_CRC32C},
	{DF_PROP_LABEL, DF_ICON_FLAG, DD_STR(""), DD_STR("label"), DF_T_PROP_NAME_LABEL, DF_PROP_TYPE_STRING,
     DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE, DF_PRESENCE_RATING_LABEL},
	{DF_PROP_DOC_ID, DF_ICON_STAR, DD_STR(""), DD_STR("document.id"), DF_T_PROP_NAME_DOC_ID, DF_PROP_TYPE_INT32,
     DF_PROP_STYLE_NONE, DF_PRESENCE_DOC_ID},
	{DF_PROP_PANORAMA, DF_ICON_WORLD, DD_STR(""), DD_STR("panorama.projection"), DF_TEXT_EMPTY, DF_PROP_TYPE_INT32,
     DF_PROP_STYLE_NONE, DF_PRESENCE_PANORAMA},
	{DF_PROP_COLOR_PROFILE, DF_ICON_STAR, DD_STR(""), DD_STR("color.profile"), DF_T_PROP_NAME_COLOR_PROFILE,
     DF_PROP_TYPE_STRING, DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE, 0},
	{DF_PROP_HDR, DF_ICON_STAR, DD_STR(""), DD_STR("hdr"), DF_T_PROP_NAME_HDR, DF_PROP_TYPE_STRING,
     DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE, 0},
	{DF_PROP_BIT_DEPTH, DF_ICON_STAR, DD_STR(""), DD_STR("bit.depth"), DF_T_PROP_NAME_BIT_DEPTH, DF_PROP_TYPE_INT32,
     DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE, 0},
	{DF_PROP_FRAME_RATE, DF_ICON_VIDEO, DD_STR(""), DD_STR("frame.rate"), DF_T_PROP_NAME_FRAME_RATE,
     DF_PROP_TYPE_FLOAT32,
     DF_PROP_STYLE_FUZZY_SEARCH | DF_PROP_STYLE_GROUPABLE | DF_PROP_STYLE_SORTABLE | DF_PROP_STYLE_AUTO_COMPLETE, 0},
	{DF_PROP_CONTENTS, DF_ICON_STAR, DD_STR(""), DD_STR("contents"), DF_T_PROP_NAME_CONTENTS, DF_PROP_TYPE_STRING,
     DF_PROP_STYLE_MULTI_VALUE, 0},
	{DF_PROP_PICTURE_FLAGS, DF_ICON_STAR, DD_STR(""), DD_STR("picture.flags"), DF_TEXT_EMPTY, DF_PROP_TYPE_INT32,
     DF_PROP_STYLE_NONE, 0},
	{DF_PROP_PERSON, DF_ICON_PERSON, DD_STR(""), DD_STR("person"), DF_T_PROP_NAME_PERSON, DF_PROP_TYPE_STRING,
     DF_PROP_STYLE_MULTI_VALUE | DF_PROP_STYLE_AUTO_COMPLETE, DF_PRESENCE_PERSON},
	{DF_PROP_FACE_REGIONS, DF_ICON_PERSON, DD_STR(""), DD_STR("face.regions"), DF_TEXT_EMPTY, DF_PROP_TYPE_STRING,
     DF_PROP_STYLE_NONE, 0},
	{DF_PROP_ICC_PROFILE, DF_ICON_STAR, DD_STR(""), DD_STR("icc.profile"), DF_TEXT_EMPTY, DF_PROP_TYPE_STRING,
     DF_PROP_STYLE_NONE, 0},
	{DF_PROP_COLOUR_CODING, DF_ICON_STAR, DD_STR(""), DD_STR("colour.coding"), DF_TEXT_EMPTY, DF_PROP_TYPE_INT32,
     DF_PROP_STYLE_NONE, 0},
};

_Static_assert(sizeof(prop_keys) / sizeof(prop_keys[0]) == DF_PROP_KEY_COUNT,
               "prop_keys table size must match DF_PROP_KEY_COUNT");

const df_prop_key* df_prop_key_of(df_prop_id id)
{
	if (id == DF_PROP_NONE)
	{
		return &prop_key_none;
	}
	for (size_t i = 0; i < DF_PROP_KEY_COUNT; ++i)
	{
		if (prop_keys[i].id == id)
		{
			return &prop_keys[i];
		}
	}
	return &prop_key_none;
}

const df_prop_key* df_prop_from_id(uint16_t id)
{
	return df_prop_key_of((df_prop_id)id);
}

dd_string df_prop_key_text(const df_prop_key* k)
{
	if (k == NULL)
	{
		return df_cs("");
	}
	if (k->text != DF_TEXT_EMPTY)
	{
		return df_tt(k->text);
	}
	if (k->id == DF_PROP_PANORAMA) return df_cs("panorama");
	if (k->id == DF_PROP_PICTURE_FLAGS) return df_cs("picture");
	if (k->id == DF_PROP_FACE_REGIONS) return df_cs("face regions");
	if (k->id == DF_PROP_ICC_PROFILE) return df_cs("icc profile");
	if (k->id == DF_PROP_COLOUR_CODING) return df_cs("colour coding");
	return k->name;
}

typedef struct prop_alias
{
	const char* alias;
	df_prop_id id;
} prop_alias;

static const prop_alias prop_aliases[] = {
	{"albums", DF_PROP_ALBUM},
	{"genres", DF_PROP_GENRE},
	{"lenses", DF_PROP_LENS},
	{"aperture", DF_PROP_F_NUMBER},
	{"camera", DF_PROP_CAMERA_MODEL},
	{"cameraManufacturer", DF_PROP_CAMERA_MANUFACTURER},
	{"cameraModel", DF_PROP_CAMERA_MODEL},
	{"cameramake", DF_PROP_CAMERA_MANUFACTURER},
	{"cameramodel", DF_PROP_CAMERA_MODEL},
	{"cameras", DF_PROP_CAMERA_MODEL},
	{"caption", DF_PROP_DESCRIPTION},
	{"city", DF_PROP_LOCATION_PLACE},
	{"changed", DF_PROP_MODIFIED},
	{"copyright", DF_PROP_COPYRIGHT_NOTICE},
	{"creator", DF_PROP_COPYRIGHT_CREATOR},
	{"source", DF_PROP_COPYRIGHT_SOURCE},
	{"countries", DF_PROP_LOCATION_COUNTRY},
	{"country", DF_PROP_LOCATION_COUNTRY},
	{"created", DF_PROP_CREATED_UTC},
	{"created.exif", DF_PROP_CREATED_EXIF},
	{"digitized", DF_PROP_CREATED_UTC},
	{"original", DF_PROP_CREATED_EXIF},
	{"credit", DF_PROP_COPYRIGHT_CREDIT},
	{"credits", DF_PROP_COPYRIGHT_CREDIT},
	{"comm", DF_PROP_COMMENT},
	{"desc", DF_PROP_DESCRIPTION},
	{"dimensions", DF_PROP_DIMENSIONS},
	{"exposureTime", DF_PROP_EXPOSURE_TIME},
	{"exposure", DF_PROP_EXPOSURE_TIME},
	{"film", DF_PROP_FOCAL_LENGTH_35MM_EQUIVALENT},
	{"filmEquivalent", DF_PROP_FOCAL_LENGTH_35MM_EQUIVALENT},
	{"fspot", DF_PROP_F_NUMBER},
	{"fnumber", DF_PROP_F_NUMBER},
	{"focalLength", DF_PROP_FOCAL_LENGTH},
	{"focalLength35mmEquivalent", DF_PROP_FOCAL_LENGTH_35MM_EQUIVALENT},
	{"iso", DF_PROP_ISO_SPEED},
	{"isospeed", DF_PROP_ISO_SPEED},
	{"latitude", DF_PROP_LATITUDE},
	{"lens", DF_PROP_LENS},
	{"longitude", DF_PROP_LONGITUDE},
	{"make", DF_PROP_CAMERA_MANUFACTURER},
	{"megapixels", DF_PROP_MEGAPIXELS},
	{"pixels", DF_PROP_MEGAPIXELS},
	{"megapixel", DF_PROP_MEGAPIXELS},
	{"model", DF_PROP_CAMERA_MODEL},
	{"modified", DF_PROP_MODIFIED},
	{"mp", DF_PROP_MEGAPIXELS},
	{"orientation", DF_PROP_ORIENTATION},
	{"rating", DF_PROP_RATING},
	{"ratings", DF_PROP_RATING},
	{"size", DF_PROP_FILE_SIZE},
	{"filesize", DF_PROP_FILE_SIZE},
	{"speed", DF_PROP_ISO_SPEED},
	{"star", DF_PROP_RATING},
	{"stars", DF_PROP_RATING},
	{"state", DF_PROP_LOCATION_STATE},
	{"programme", DF_PROP_SHOW},
	{"program", DF_PROP_SHOW},
	{"tag", DF_PROP_TAG},
	{"tagged", DF_PROP_TAG},
	{"tags", DF_PROP_TAG},
	{"people", DF_PROP_PERSON},
	{"taken", DF_PROP_CREATED_EXIF},
	{"timeline", DF_PROP_CREATED_EXIF},
	{"updated", DF_PROP_MODIFIED},
	{"when", DF_PROP_CREATED_EXIF},
	{"years", DF_PROP_YEAR},
	{"year", DF_PROP_YEAR},
	{"color", DF_PROP_COLOR_PROFILE},
	{"colour", DF_PROP_COLOR_PROFILE},
	{"colour.profile", DF_PROP_COLOR_PROFILE},
	{"colorprofile", DF_PROP_COLOR_PROFILE},
	{"colourprofile", DF_PROP_COLOR_PROFILE},
	{"profile", DF_PROP_COLOR_PROFILE},
	{"icc", DF_PROP_COLOR_PROFILE},
	{"bits", DF_PROP_BIT_DEPTH},
	{"bitdepth", DF_PROP_BIT_DEPTH},
	{"depth", DF_PROP_BIT_DEPTH},
	{"fps", DF_PROP_FRAME_RATE},
	{"framerate", DF_PROP_FRAME_RATE},
	{"content", DF_PROP_CONTENTS},
};

const df_prop_key* df_prop_from_prefix(dd_string scope)
{
	for (size_t i = 0; i < sizeof(prop_aliases) / sizeof(prop_aliases[0]); ++i)
	{
		if (txt_icmp(df_cs(prop_aliases[i].alias), scope) == 0)
		{
			return df_prop_key_of(prop_aliases[i].id);
		}
	}

	for (size_t i = 0; i < DF_PROP_KEY_COUNT; ++i)
	{
		if (txt_icmp(prop_keys[i].name, scope) == 0)
		{
			return &prop_keys[i];
		}
	}

	if (txt_icmp(scope, df_cs("created")) == 0 || txt_icmp(scope, df_tt(DF_T_QUERY_CREATED)) == 0)
	{
		return df_prop_key_of(DF_PROP_CREATED_UTC);
	}
	if (txt_icmp(scope, df_tt(DF_T_QUERY_ORIGINAL)) == 0)
	{
		return df_prop_key_of(DF_PROP_CREATED_EXIF);
	}
	if (txt_icmp(scope, df_cs("modified")) == 0 || txt_icmp(scope, df_tt(DF_T_QUERY_MODIFIED)) == 0)
	{
		return df_prop_key_of(DF_PROP_MODIFIED);
	}

	return &prop_key_none;
}

typedef struct prop_id_view
{
	const df_prop_id* p;
	size_t len;
} prop_id_view;

static bool id_in_list(df_prop_id id, prop_id_view list)
{
	for (size_t i = 0; i < list.len; ++i)
	{
		if (list.p[i] == id)
		{
			return true;
		}
	}
	return false;
}

static void sort_scopes(df_prop_scope_slice arr)
{
	for (size_t i = 1; i < arr.len; ++i)
	{
		const df_prop_scope key = arr.p[i];
		size_t j = i;
		while (j > 0 && txt_icmp(arr.p[j - 1].scope, key.scope) > 0)
		{
			arr.p[j] = arr.p[j - 1];
			--j;
		}
		arr.p[j] = key;
	}
}

size_t df_search_scopes(df_prop_scope_slice out)
{
	static const df_prop_id exclusions[] = {
		DF_PROP_COMMENT,        DF_PROP_DESCRIPTION,
		DF_PROP_CREATED_EXIF,   DF_PROP_CREATED_DIGITIZED,
		DF_PROP_CREATED_UTC,    DF_PROP_DISK_NUM,
		DF_PROP_DIMENSIONS,     DF_PROP_EPISODE,
		DF_PROP_EXPOSURE_TIME,  DF_PROP_FOCAL_LENGTH_35MM_EQUIVALENT,
		DF_PROP_PIXEL_FORMAT,   DF_PROP_ISO_SPEED,
		DF_PROP_ALTITUDE,       DF_PROP_GPS_SPEED,
		DF_PROP_LATITUDE,       DF_PROP_LONGITUDE,
		DF_PROP_MEDIA_CATEGORY, DF_PROP_MEGAPIXELS,
		DF_PROP_MODIFIED,       DF_PROP_ORIENTATION,
		DF_PROP_RATING,         DF_PROP_FILE_SIZE,
		DF_PROP_STREAMS,        DF_PROP_TRACK_NUM,
		DF_PROP_UNIQUE_ID,      DF_PROP_FILE_NAME,
		DF_PROP_RAW_FILE_NAME,  DF_PROP_CRC32C,
		DF_PROP_DOC_ID,         DF_PROP_DATES_PACKED,
		DF_PROP_PANORAMA,       DF_PROP_PICTURE_FLAGS,
		DF_PROP_FACE_REGIONS,   DF_PROP_ICC_PROFILE,
		DF_PROP_COLOUR_CODING,  DF_PROP_ENCODING_TOOL,
	};
	const prop_id_view excl_view = {exclusions, sizeof(exclusions) / sizeof(exclusions[0])};

	if (out.len == 0)
	{
		return 0;
	}

	out.p[0].scope = df_cs("any");
	out.p[0].type = &prop_key_none;
	size_t count = 1;

	for (size_t i = 0; i < DF_PROP_KEY_COUNT && count < out.len; ++i)
	{
		if (!id_in_list(prop_keys[i].id, excl_view))
		{
			out.p[count].scope = prop_keys[i].name;
			out.p[count].type = &prop_keys[i];
			++count;
		}
	}

	if (count > 1)
	{
		const df_prop_scope_slice tail = {out.p + 1, count - 1};
		sort_scopes(tail);
	}
	return count;
}

size_t df_key_scopes(df_prop_scope_slice out)
{
	static const df_prop_id exclusions[] = {
		DF_PROP_CREATED_DIGITIZED, DF_PROP_DATES_PACKED, DF_PROP_PANORAMA,
		DF_PROP_PICTURE_FLAGS,     DF_PROP_CRC32C,       DF_PROP_ENCODING_TOOL,
		DF_PROP_MEDIA_CATEGORY,    DF_PROP_STREAMS,      DF_PROP_UNIQUE_ID,
		DF_PROP_FACE_REGIONS,      DF_PROP_ICC_PROFILE,  DF_PROP_COLOUR_CODING,
	};
	const prop_id_view excl_view = {exclusions, sizeof(exclusions) / sizeof(exclusions[0])};

	size_t count = 0;
	for (size_t i = 0; i < DF_PROP_KEY_COUNT && count < out.len; ++i)
	{
		if (!id_in_list(prop_keys[i].id, excl_view))
		{
			out.p[count].scope = prop_keys[i].name;
			out.p[count].type = &prop_keys[i];
			++count;
		}
	}

	const df_prop_scope_slice filled = {out.p, count};
	sort_scopes(filled);
	return count;
}

/* ---- Number pairs -------------------------------------------------------------------------------------------- */

static bool scan_int(dd_string* s, int32_t* out)
{
	while (s->len > 0 && txt_str_is_white_space(s->p[0]))
	{
		s->p += 1;
		s->len -= 1;
	}
	if (s->len > 0 && s->p[0] == '+')
	{
		s->p += 1;
		s->len -= 1;
	}
	if (s->len == 0)
	{
		return false;
	}
	bool neg = false;
	if (s->p[0] == '-')
	{
		neg = true;
		s->p += 1;
		s->len -= 1;
	}
	if (s->len == 0 || s->p[0] < '0' || s->p[0] > '9')
	{
		return false;
	}
	int64_t val = 0;
	while (s->len > 0 && s->p[0] >= '0' && s->p[0] <= '9')
	{
		val = val * 10 + (int64_t)(s->p[0] - '0');
		if (val > INT32_MAX)
		{
			return false;
		}
		s->p += 1;
		s->len -= 1;
	}
	*out = (int32_t)(neg ? -val : val);
	return true;
}

static bool parse_int_ratio(dd_string s, int32_t* x, int32_t* y)
{
	if (!scan_int(&s, x) || s.len == 0 || s.p[0] != '/')
	{
		return false;
	}
	s.p += 1;
	s.len -= 1;
	return scan_int(&s, y);
}

df_xy32 df_xy32_parse(dd_string r)
{
	if (txt_str_is_num(r))
	{
		df_xy32 res = {txt_to_int(r), 0};
		return res;
	}
	int32_t x = 0;
	int32_t y = 0;
	if (parse_int_ratio(r, &x, &y))
	{
		df_xy32 res = {x, y};
		return res;
	}
	df_xy32 z = {0, 0};
	return z;
}

df_xy16 df_xy16_parse(dd_string r)
{
	if (txt_str_is_num(r))
	{
		return df_number_pair(txt_to_int(r), 0);
	}
	int32_t x = 0;
	int32_t y = 0;
	if (parse_int_ratio(r, &x, &y))
	{
		return df_number_pair(x, y);
	}
	df_xy16 z = {0, 0};
	return z;
}

dd_string df_xy32_str(df_xy32 xy, dd_slice_u8 out)
{
	LD_CHECK(out.p != NULL && out.len > 0);
	char buf[48];
	const int len = xy.y == 0 ? snprintf(buf, sizeof buf, "%" PRId32, xy.x)
	                          : snprintf(buf, sizeof buf, "%" PRId32 "/%" PRId32, xy.x, xy.y);
	if (len <= 0)
	{
		out.p[0] = 0;
		return dd_string_make(out.p, 0);
	}
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, (size_t)len));
}

dd_string df_xy16_str(df_xy16 xy, dd_slice_u8 out)
{
	LD_CHECK(out.p != NULL && out.len > 0);
	char buf[32];
	const int len = xy.y == 0 ? snprintf(buf, sizeof buf, "%d", (int)xy.x)
	                          : snprintf(buf, sizeof buf, "%d/%d", (int)xy.x, (int)xy.y);
	if (len <= 0)
	{
		out.p[0] = 0;
		return dd_string_make(out.p, 0);
	}
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, (size_t)len));
}

/* ---- Panorama geometry --------------------------------------------------------------------------------------- */

bool df_panorama_geometry_equal(const df_panorama_geometry* a, const df_panorama_geometry* b)
{
	return a->full_width == b->full_width && a->full_height == b->full_height && a->cropped_left == b->cropped_left &&
	       a->cropped_top == b->cropped_top && a->cropped_width == b->cropped_width &&
	       a->cropped_height == b->cropped_height;
}

bool df_panorama_geometry_is_valid(const df_panorama_geometry* g)
{
	return g->full_width > 0 && g->full_height > 0 && g->cropped_width > 0 && g->cropped_height > 0 &&
	       g->cropped_left >= 0 && g->cropped_top >= 0 &&
	       (int64_t)g->cropped_left + g->cropped_width <= g->full_width &&
	       (int64_t)g->cropped_top + g->cropped_height <= g->full_height;
}

df_panorama_geometry df_panorama_geometry_assumed(ld_size source)
{
	if (source.width <= 0 || source.height <= 0)
	{
		df_panorama_geometry z = {0, 0, 0, 0, 0, 0};
		return z;
	}
	const int32_t full_height = df_max_i32(source.height, source.width / 2);
	df_panorama_geometry g = {
		source.width, full_height, 0, (full_height - source.height) / 2, source.width, source.height,
	};
	return g;
}

df_panorama_geometry df_panorama_geometry_resolve(const df_panorama_geometry* declared, ld_size source)
{
	if (df_panorama_geometry_is_valid(declared) && declared->cropped_width == source.width &&
	    declared->cropped_height == source.height)
	{
		return *declared;
	}
	return df_panorama_geometry_assumed(source);
}

/* ---- Item metadata ------------------------------------------------------------------------------------------- */

bool df_is_in_progress(double position, int32_t length_seconds)
{
	if (position <= 0.0 || length_seconds <= 0)
	{
		return false;
	}
	const double length = (double)length_seconds;
	const double min_pos = 60.0 < length * 0.05 ? 60.0 : length * 0.05;
	return position >= min_pos && position <= length * 0.95;
}

df_item_metadata df_item_metadata_empty(void)
{
	df_item_metadata md;
	memset(&md, 0, sizeof md);
	md.coordinate = df_gps_empty();
	md.orientation = DD_ORIENTATION_TOP_LEFT;
	return md;
}

bool df_item_metadata_displays_as_panorama(const df_item_metadata* md)
{
	if (df_item_metadata_is_panorama(md))
	{
		return true;
	}
	enum
	{
		MIN_LONG_EDGE = 4000
	};
	const int32_t long_edge = df_max_i32((int32_t)md->width, (int32_t)md->height);
	const int32_t short_edge = df_min_i32((int32_t)md->width, (int32_t)md->height);
	return short_edge > 0 && long_edge >= MIN_LONG_EDGE && long_edge >= short_edge * 2;
}

static dd_string primaries_name(uint8_t primaries, bool video)
{
	switch (primaries)
	{
	case 1: return video ? df_cs("BT.709") : df_cs("sRGB");
	case 5:
	case 6: return df_cs("BT.601");
	case 9: return df_cs("BT.2020");
	case 11: return df_cs("DCI-P3");
	case 12: return df_cs("Display P3");
	default: return df_cs("");
	}
}

void df_item_metadata_read_colour(df_item_metadata* md, df_item_details* details)
{
	if (!df_item_metadata_has_stated_colour(md, details))
	{
		return;
	}

	const bool video = (md->picture_flags & DF_PICTURE_VIDEO) != 0;
	details->color_profile = df_interned_text(details->icc_profile).len != 0
	                             ? details->icc_profile
	                             : df_interned_of(primaries_name(details->colour_primaries, video));

	if (details->colour_transfer == 16)
	{
		md->hdr = DF_HDR_PQ;
	}
	else if (details->colour_transfer == 18)
	{
		md->hdr = DF_HDR_HLG;
	}
	else if ((md->picture_flags & DF_PICTURE_GAIN_MAP) != 0)
	{
		md->hdr = DF_HDR_GAIN_MAP;
	}
	else
	{
		md->hdr = DF_HDR_NONE;
	}
}

df_search_presence_mask df_item_metadata_calc_search_presence(const df_item_metadata* md)
{
	const df_item_details* details = df_item_details_of(md);
	df_search_presence_mask result = 0;

	if (df_interned_text(details->album).len != 0) result |= df_prop_key_of(DF_PROP_ALBUM)->search_presence_bit;
	if (df_interned_text(details->album_artist).len != 0)
		result |= df_prop_key_of(DF_PROP_ALBUM_ARTIST)->search_presence_bit;
	if (df_interned_text(details->artist).len != 0) result |= df_prop_key_of(DF_PROP_ARTIST)->search_presence_bit;
	if (df_interned_text(details->audio_codec).len != 0)
		result |= df_prop_key_of(DF_PROP_AUDIO_CODEC)->search_presence_bit;
	if (details->audio_sample_type != 0) result |= df_prop_key_of(DF_PROP_AUDIO_SAMPLE_TYPE)->search_presence_bit;
	if (details->audio_sample_rate != 0) result |= df_prop_key_of(DF_PROP_AUDIO_SAMPLE_RATE)->search_presence_bit;
	if (df_interned_text(details->bitrate).len != 0) result |= df_prop_key_of(DF_PROP_BITRATE)->search_presence_bit;
	if (df_interned_text(md->camera_manufacturer).len != 0)
		result |= df_prop_key_of(DF_PROP_CAMERA_MANUFACTURER)->search_presence_bit;
	if (df_interned_text(md->camera_model).len != 0)
		result |= df_prop_key_of(DF_PROP_CAMERA_MODEL)->search_presence_bit;
	if (df_interned_text(md->location_place).len != 0)
		result |= df_prop_key_of(DF_PROP_LOCATION_PLACE)->search_presence_bit;
	if (df_interned_text(details->comment).len != 0) result |= df_prop_key_of(DF_PROP_COMMENT)->search_presence_bit;
	if (df_interned_text(details->copyright_creator).len != 0)
		result |= df_prop_key_of(DF_PROP_COPYRIGHT_CREATOR)->search_presence_bit;
	if (df_interned_text(details->copyright_credit).len != 0)
		result |= df_prop_key_of(DF_PROP_COPYRIGHT_CREDIT)->search_presence_bit;
	if (df_interned_text(details->copyright_notice).len != 0)
		result |= df_prop_key_of(DF_PROP_COPYRIGHT_NOTICE)->search_presence_bit;
	if (df_interned_text(details->copyright_source).len != 0)
		result |= df_prop_key_of(DF_PROP_COPYRIGHT_SOURCE)->search_presence_bit;
	if (df_interned_text(details->copyright_url).len != 0)
		result |= df_prop_key_of(DF_PROP_COPYRIGHT_URL)->search_presence_bit;
	if (df_interned_text(md->location_country).len != 0)
		result |= df_prop_key_of(DF_PROP_LOCATION_COUNTRY)->search_presence_bit;
	if (df_interned_text(md->description).len != 0) result |= df_prop_key_of(DF_PROP_DESCRIPTION)->search_presence_bit;
	if (df_interned_text(md->file_name).len != 0) result |= df_prop_key_of(DF_PROP_FILE_NAME)->search_presence_bit;
	if (df_interned_text(details->genre).len != 0) result |= df_prop_key_of(DF_PROP_GENRE)->search_presence_bit;
	if (df_interned_text(md->lens).len != 0) result |= df_prop_key_of(DF_PROP_LENS)->search_presence_bit;
	if (df_interned_text(details->pixel_format).len != 0)
		result |= df_prop_key_of(DF_PROP_PIXEL_FORMAT)->search_presence_bit;
	if (df_interned_text(details->show).len != 0) result |= df_prop_key_of(DF_PROP_SHOW)->search_presence_bit;
	if (df_interned_text(details->game).len != 0) result |= df_prop_key_of(DF_PROP_GAME)->search_presence_bit;
	if (df_interned_text(details->system).len != 0) result |= df_prop_key_of(DF_PROP_SYSTEM)->search_presence_bit;
	if (df_interned_text(md->location_state).len != 0)
		result |= df_prop_key_of(DF_PROP_LOCATION_STATE)->search_presence_bit;
	if (df_interned_text(details->synopsis).len != 0) result |= df_prop_key_of(DF_PROP_SYNOPSIS)->search_presence_bit;
	if (df_interned_text(details->composer).len != 0) result |= df_prop_key_of(DF_PROP_COMPOSER)->search_presence_bit;
	if (df_interned_text(details->encoder).len != 0) result |= df_prop_key_of(DF_PROP_ENCODER)->search_presence_bit;
	if (df_interned_text(details->publisher).len != 0) result |= df_prop_key_of(DF_PROP_PUBLISHER)->search_presence_bit;
	if (df_interned_text(details->performer).len != 0) result |= df_prop_key_of(DF_PROP_PERFORMER)->search_presence_bit;
	if (df_interned_text(md->title).len != 0) result |= df_prop_key_of(DF_PROP_TITLE)->search_presence_bit;
	if (df_interned_text(details->video_codec).len != 0)
		result |= df_prop_key_of(DF_PROP_VIDEO_CODEC)->search_presence_bit;
	if (md->width != 0) result |= df_prop_key_of(DF_PROP_DIMENSIONS)->search_presence_bit;
	if (md->height != 0) result |= df_prop_key_of(DF_PROP_DIMENSIONS)->search_presence_bit;
	if (md->iso_speed != 0) result |= df_prop_key_of(DF_PROP_ISO_SPEED)->search_presence_bit;
	if (md->focal_length != 0.0f) result |= df_prop_key_of(DF_PROP_FOCAL_LENGTH)->search_presence_bit;
	if (md->focal_length_35mm_equivalent != 0)
		result |= df_prop_key_of(DF_PROP_FOCAL_LENGTH_35MM_EQUIVALENT)->search_presence_bit;
	if (md->rating != 0) result |= df_prop_key_of(DF_PROP_RATING)->search_presence_bit;
	if (details->season != 0) result |= df_prop_key_of(DF_PROP_SEASON)->search_presence_bit;
	if (!df_xy16_is_null(details->track)) result |= df_prop_key_of(DF_PROP_TRACK_NUM)->search_presence_bit;
	if (!df_xy16_is_null(details->disk)) result |= df_prop_key_of(DF_PROP_DISK_NUM)->search_presence_bit;
	if (md->duration != 0) result |= df_prop_key_of(DF_PROP_DURATION)->search_presence_bit;
	if (!df_xy16_is_null(details->episode)) result |= df_prop_key_of(DF_PROP_EPISODE)->search_presence_bit;
	if (md->exposure_time != 0.0f) result |= df_prop_key_of(DF_PROP_EXPOSURE_TIME)->search_presence_bit;
	if (md->f_number != 0.0f) result |= df_prop_key_of(DF_PROP_F_NUMBER)->search_presence_bit;
	if (df_date_is_valid(df_date_pack_original(&md->dates)))
		result |= df_prop_key_of(DF_PROP_CREATED_EXIF)->search_presence_bit;
	if (df_date_is_valid(df_date_pack_created(&md->dates)))
		result |= df_prop_key_of(DF_PROP_CREATED_UTC)->search_presence_bit;
	if (df_item_metadata_is_panorama(md)) result |= df_prop_key_of(DF_PROP_PANORAMA)->search_presence_bit;
	if (md->year != 0) result |= df_prop_key_of(DF_PROP_YEAR)->search_presence_bit;
	if (md->orientation != DD_ORIENTATION_TOP_LEFT && md->orientation != DD_ORIENTATION_NONE)
		result |= df_prop_key_of(DF_PROP_ORIENTATION)->search_presence_bit;
	if (df_gps_is_valid(md->coordinate)) result |= df_prop_key_of(DF_PROP_LATITUDE)->search_presence_bit;
	if (md->altitude != 0.0f) result |= df_prop_key_of(DF_PROP_ALTITUDE)->search_presence_bit;
	if (details->gps_speed != 0.0f) result |= df_prop_key_of(DF_PROP_GPS_SPEED)->search_presence_bit;
	if (df_interned_text(md->tags).len != 0) result |= df_prop_key_of(DF_PROP_TAG)->search_presence_bit;
	if (df_interned_text(md->people).len != 0) result |= df_prop_key_of(DF_PROP_PERSON)->search_presence_bit;
	if (df_interned_text(details->label).len != 0) result |= df_prop_key_of(DF_PROP_LABEL)->search_presence_bit;
	if (df_interned_text(details->doc_id).len != 0) result |= df_prop_key_of(DF_PROP_DOC_ID)->search_presence_bit;

	return result;
}

dd_string df_item_metadata_format(const df_item_metadata* md, dd_string name)
{
	const df_item_details* md_details = df_item_details_of(md);
	if (txt_icmp(df_prop_key_of(DF_PROP_ALBUM)->name, name) == 0) return df_interned_text(md_details->album);
	if (txt_icmp(df_prop_key_of(DF_PROP_ALBUM_ARTIST)->name, name) == 0)
		return df_interned_text(md_details->album_artist);
	if (txt_icmp(df_prop_key_of(DF_PROP_ARTIST)->name, name) == 0) return df_interned_text(md_details->artist);
	if (txt_icmp(df_prop_key_of(DF_PROP_AUDIO_CODEC)->name, name) == 0)
		return df_interned_text(md_details->audio_codec);
	if (txt_icmp(df_prop_key_of(DF_PROP_BITRATE)->name, name) == 0) return df_interned_text(md_details->bitrate);
	if (txt_icmp(df_prop_key_of(DF_PROP_CAMERA_MANUFACTURER)->name, name) == 0)
		return df_interned_text(md->camera_manufacturer);
	if (txt_icmp(df_prop_key_of(DF_PROP_CAMERA_MODEL)->name, name) == 0) return df_interned_text(md->camera_model);
	if (txt_icmp(df_prop_key_of(DF_PROP_COMMENT)->name, name) == 0) return df_interned_text(md_details->comment);
	if (txt_icmp(df_prop_key_of(DF_PROP_COMPOSER)->name, name) == 0) return df_interned_text(md_details->composer);
	if (txt_icmp(df_prop_key_of(DF_PROP_COPYRIGHT_CREATOR)->name, name) == 0)
		return df_interned_text(md_details->copyright_creator);
	if (txt_icmp(df_prop_key_of(DF_PROP_COPYRIGHT_CREDIT)->name, name) == 0)
		return df_interned_text(md_details->copyright_credit);
	if (txt_icmp(df_prop_key_of(DF_PROP_COPYRIGHT_NOTICE)->name, name) == 0)
		return df_interned_text(md_details->copyright_notice);
	if (txt_icmp(df_prop_key_of(DF_PROP_COPYRIGHT_SOURCE)->name, name) == 0)
		return df_interned_text(md_details->copyright_source);
	if (txt_icmp(df_prop_key_of(DF_PROP_COPYRIGHT_URL)->name, name) == 0)
		return df_interned_text(md_details->copyright_url);
	if (txt_icmp(df_prop_key_of(DF_PROP_DESCRIPTION)->name, name) == 0) return df_interned_text(md->description);
	if (txt_icmp(df_prop_key_of(DF_PROP_ENCODER)->name, name) == 0) return df_interned_text(md_details->encoder);
	if (txt_icmp(df_prop_key_of(DF_PROP_FILE_NAME)->name, name) == 0) return df_interned_text(md->file_name);
	if (txt_icmp(df_prop_key_of(DF_PROP_GENRE)->name, name) == 0) return df_interned_text(md_details->genre);
	if (txt_icmp(df_prop_key_of(DF_PROP_LENS)->name, name) == 0) return df_interned_text(md->lens);
	if (txt_icmp(df_prop_key_of(DF_PROP_LOCATION_PLACE)->name, name) == 0) return df_interned_text(md->location_place);
	if (txt_icmp(df_prop_key_of(DF_PROP_LOCATION_COUNTRY)->name, name) == 0)
		return df_interned_text(md->location_country);
	if (txt_icmp(df_prop_key_of(DF_PROP_LOCATION_STATE)->name, name) == 0) return df_interned_text(md->location_state);
	if (txt_icmp(df_prop_key_of(DF_PROP_PERFORMER)->name, name) == 0) return df_interned_text(md_details->performer);
	if (txt_icmp(df_prop_key_of(DF_PROP_PIXEL_FORMAT)->name, name) == 0)
		return df_interned_text(md_details->pixel_format);
	if (txt_icmp(df_prop_key_of(DF_PROP_PUBLISHER)->name, name) == 0) return df_interned_text(md_details->publisher);
	if (txt_icmp(df_prop_key_of(DF_PROP_SHOW)->name, name) == 0) return df_interned_text(md_details->show);
	if (txt_icmp(df_prop_key_of(DF_PROP_SYNOPSIS)->name, name) == 0) return df_interned_text(md_details->synopsis);
	if (txt_icmp(df_prop_key_of(DF_PROP_TITLE)->name, name) == 0) return df_interned_text(md->title);
	if (txt_icmp(df_prop_key_of(DF_PROP_LABEL)->name, name) == 0) return df_interned_text(md_details->label);
	if (txt_icmp(df_prop_key_of(DF_PROP_VIDEO_CODEC)->name, name) == 0)
		return df_interned_text(md_details->video_codec);
	if (txt_icmp(df_prop_key_of(DF_PROP_RAW_FILE_NAME)->name, name) == 0)
		return df_interned_text(md_details->raw_file_name);
	if (txt_icmp(df_prop_key_of(DF_PROP_COLOR_PROFILE)->name, name) == 0)
		return df_interned_text(md_details->color_profile);
	return df_cs("");
}

/* ---- Descriptive & Windows fields ---------------------------------------------------------------------------- */

size_t df_descriptive_fields(const df_item_metadata* md, df_text_field_slice out)
{
	const df_item_details* details = df_item_details_of(md);
	const df_text_field candidates[3] = {
		{df_prop_key_of(DF_PROP_DESCRIPTION)->name, df_tt(DF_T_PROP_NAME_DESCRIPTION),
	     df_interned_text(md->description), false},
		{df_prop_key_of(DF_PROP_SYNOPSIS)->name, df_tt(DF_T_PROP_NAME_SYNOPSIS), df_interned_text(details->synopsis),
	     false},
		{df_prop_key_of(DF_PROP_COMMENT)->name, df_tt(DF_T_PROP_NAME_COMMENT), df_interned_text(details->comment),
	     false},
	};

	size_t count = 0;
	for (size_t i = 0; i < 3 && count < out.len; ++i)
	{
		if (candidates[i].text.len == 0)
		{
			continue;
		}
		bool dup = false;
		for (size_t j = 0; j < count; ++j)
		{
			if (dd_string_eq(out.p[j].text, candidates[i].text))
			{
				dup = true;
				break;
			}
		}
		out.p[count] = candidates[i];
		out.p[count].duplicate = dup;
		++count;
	}
	return count;
}

static bool same_windows_text(dd_string a, dd_string b)
{
	a = txt_str_trim(a);
	b = txt_str_trim(b);
	size_t i = 0;
	size_t j = 0;

	while (true)
	{
		while (i < a.len && a.p[i] == '\r')
		{
			++i;
		}
		while (j < b.len && b.p[j] == '\r')
		{
			++j;
		}
		if (i == a.len || j == b.len)
		{
			return i == a.len && j == b.len;
		}
		if (a.p[i] != b.p[j])
		{
			return false;
		}
		++i;
		++j;
	}
}

size_t df_windows_differences(const df_item_metadata* md, const df_windows_text* windows,
                              df_windows_difference_slice out)
{
	const struct
	{
		dd_string id;
		dd_string name;
		dd_string text;
		dd_string shown;
	} candidates[3] = {
		{df_cs("windows_title"), df_tt(DF_T_WINDOWS_TITLE), windows->title, df_interned_text(md->title)},
		{df_cs("windows_subject"), df_tt(DF_T_WINDOWS_SUBJECT), windows->subject, df_interned_text(md->description)},
		{df_cs("windows_comment"), df_tt(DF_T_WINDOWS_COMMENT), windows->comment,
	     df_interned_text(df_item_details_of(md)->comment)},
	};

	size_t count = 0;
	for (size_t i = 0; i < 3 && count < out.len; ++i)
	{
		if (txt_str_trim(candidates[i].text).len != 0 && !same_windows_text(candidates[i].text, candidates[i].shown))
		{
			out.p[count].id = candidates[i].id;
			out.p[count].name = candidates[i].name;
			out.p[count].text = candidates[i].text;
			++count;
		}
	}
	return count;
}

/* ---- Rounding & formatting helpers --------------------------------------------------------------------------- */

static dd_string locale_decimal_sep(dd_slice_u8 buf)
{
	uint8_t arena_buf[128];
	dd_arena scratch = {0};
	dd_arena_init(&scratch, dd_slice_u8_make(arena_buf, sizeof arena_buf));
	sys_locale_numbers fmt = {0};
	if (sys_locale_number_format(&scratch, &fmt) == DD_OK && fmt.decimal.len > 0)
	{
		return df_text_copy(buf, fmt.decimal);
	}
	return df_text_copy(buf, df_cs("."));
}

int64_t df_exp_round(double d)
{
	const int64_t n = txt_number_round64(d);
	if (d >= 950.0) return txt_number_round64_i(n, 1000) * 1000;
	if (d >= 95.0) return txt_number_round64_i(n, 100) * 100;
	if (d >= 5.0) return txt_number_round64_i(n, 10) * 10;
	return n;
}

double df_closest_fstop(double fs)
{
	// clang-format off
	static const double stops[] = {
		0.7, 0.8, 0.9, 1.0, 1.1, 1.2, 1.3, 1.4, 1.5, 1.6, 1.7, 1.8, 2.0, 2.2, 2.4, 2.5, 2.6, 2.8,
		3.2, 3.3, 3.4, 3.5, 3.7, 3.8, 4.0, 4.4, 4.5, 4.8, 5.0, 5.2, 5.6, 6.2, 6.3, 6.7, 7.1, 7.3,
		8.0, 8.7, 9.0, 9.5, 10.0, 11.0, 12.0, 13.0, 14.0, 15.0, 16.0, 17.0, 18.0, 19.0, 20.0, 21.0, 22.0, 27.0
	};
	// clang-format on
	const size_t count = sizeof(stops) / sizeof(stops[0]);
	size_t lo = 0;
	size_t hi = count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		if (stops[mid] < fs)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	if (lo == count) return stops[count - 1];
	if (lo == 0) return stops[0];
	return fabs(stops[lo - 1] - fs) < fabs(stops[lo] - fs) ? stops[lo - 1] : stops[lo];
}

typedef struct df_magnitude
{
	int64_t n;
	int64_t d;
	char c;
	const char* label;
} df_magnitude;

static const df_magnitude magnitudes[] = {
	{INT64_C(0), INT64_C(0), 0, ""},
	{INT64_C(1), INT64_C(1), 'B', "<1K"},
	{INT64_C(10), INT64_C(1), 'B', "<1K"},
	{INT64_C(100), INT64_C(1), 'B', "<1K"},
	{INT64_C(1000), INT64_C(1000), 'K', "1K"},
	{INT64_C(10000), INT64_C(1000), 'K', "10K"},
	{INT64_C(100000), INT64_C(1000), 'K', "100K"},
	{INT64_C(1000000), INT64_C(1000000), 'M', "1M"},
	{INT64_C(10000000), INT64_C(1000000), 'M', "10M"},
	{INT64_C(100000000), INT64_C(1000000), 'M', "100M"},
	{INT64_C(1000000000), INT64_C(1000000000), 'G', "1G"},
	{INT64_C(10000000000), INT64_C(1000000000), 'G', "10G"},
	{INT64_C(100000000000), INT64_C(1000000000), 'G', "100G"},
	{INT64_C(1000000000000), INT64_C(1000000000000), 'T', "1T"},
	{INT64_C(10000000000000), INT64_C(1000000000000), 'T', "10T"},
	{INT64_C(100000000000000), INT64_C(1000000000000), 'T', "100T"},
	{INT64_C(1000000000000000), INT64_C(1000000000000000), 'P', "1P"},
	{INT64_C(10000000000000000), INT64_C(1000000000000000), 'P', "10P"},
	{INT64_C(100000000000000000), INT64_C(1000000000000000), 'P', "100P"},
	{INT64_C(1000000000000000000), INT64_C(1000000000000000000), 'E', "1E"},
};

static uint64_t u64_diff(uint64_t a, uint64_t b)
{
	return a > b ? a - b : b - a;
}

static df_magnitude find_magnitude(int64_t n)
{
	const size_t count = sizeof(magnitudes) / sizeof(magnitudes[0]);
	size_t lo = 0;
	size_t hi = count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		if (magnitudes[mid].n < n)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	if (lo == 0) return magnitudes[0];
	if (lo < count)
	{
		const uint64_t dif_lo = u64_diff((uint64_t)magnitudes[lo - 1].n, (uint64_t)n);
		const uint64_t dif_hi = u64_diff((uint64_t)magnitudes[lo].n, (uint64_t)n);
		return dif_lo < dif_hi ? magnitudes[lo - 1] : magnitudes[lo];
	}
	return magnitudes[count - 1];
}

int64_t df_size_bucket(int64_t n)
{
	return find_magnitude(n).n;
}

dd_string df_format_magnitude(uint64_t bytes)
{
	const int64_t n = bytes > (uint64_t)INT64_MAX ? INT64_MAX : (int64_t)bytes;
	return df_cs(find_magnitude(n).label);
}

dd_string df_format_exposure(double d, dd_slice_u8 out)
{
	LD_CHECK(out.p != NULL && out.len > 0);
	if (d == 0.0)
	{
		out.p[0] = 0;
		return dd_string_make(out.p, 0);
	}
	char buf[48];
	const int len = d < 1.0 ? snprintf(buf, sizeof buf, "1/%" PRId32 "s", txt_number_round32(1.0 / d))
	                        : snprintf(buf, sizeof buf, "%" PRId32 "s", txt_number_round32(d));
	if (len <= 0)
	{
		out.p[0] = 0;
		return dd_string_make(out.p, 0);
	}
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, (size_t)len));
}

dd_string df_format_focal_length(double d, int32_t film_equivalent, dd_slice_u8 out)
{
	LD_CHECK(out.p != NULL && out.len > 0);
	if (d == 0.0)
	{
		return df_text_copy(out, df_cs("0mm"));
	}
	char buf[64];
	int len = 0;
	if (film_equivalent != 0)
	{
		len = snprintf(buf, sizeof buf, "%.1fmm (%" PRId32 "mm film eq)", d, film_equivalent);
	}
	else if (d < 1.0)
	{
		len = snprintf(buf, sizeof buf, "%.1fmm", d);
	}
	else
	{
		len = snprintf(buf, sizeof buf, "%.0fmm", d);
	}
	if (len <= 0)
	{
		out.p[0] = 0;
		return dd_string_make(out.p, 0);
	}
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, (size_t)len));
}

dd_string df_format_rating(int32_t i, dd_slice_u8 out)
{
	LD_CHECK(out.p != NULL && out.len > 0);
	if (i == -1)
	{
		return df_text_copy(out, df_tt(DF_T_COMMAND_RATE_REJECTED));
	}
	if (i >= 1 && i <= 5)
	{
		char buf[16];
		const int len = snprintf(buf, sizeof buf, "%" PRId32, i);
		return df_text_copy(out, dd_string_make((const uint8_t*)buf, (size_t)len));
	}
	return df_text_copy(out, df_tt(DF_T_NONE));
}

dd_string df_format_label(dd_string label)
{
	if (txt_icmp(label, df_cs("select")) == 0) return df_tt(DF_T_COMMAND_LABEL_SELECT);
	if (txt_icmp(label, df_cs("second")) == 0) return df_tt(DF_T_COMMAND_LABEL_SECOND);
	if (txt_icmp(label, df_cs("approved")) == 0) return df_tt(DF_T_COMMAND_LABEL_APPROVED);
	if (txt_icmp(label, df_cs("review")) == 0) return df_tt(DF_T_COMMAND_LABEL_REVIEW);
	if (txt_icmp(label, df_cs("to do")) == 0) return df_tt(DF_T_COMMAND_LABEL_TO_DO);
	return label.len == 0 ? df_tt(DF_T_NONE) : label;
}

dd_string df_format_iso(int32_t i, dd_slice_u8 out)
{
	LD_CHECK(out.p != NULL && out.len > 0);
	char buf[32];
	const int len = snprintf(buf, sizeof buf, "ISO%" PRId32, i);
	if (len <= 0)
	{
		out.p[0] = 0;
		return dd_string_make(out.p, 0);
	}
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, (size_t)len));
}

dd_string df_format_gps(double d, dd_slice_u8 out)
{
	LD_CHECK(out.p != NULL && out.len > 0);
	if (fabs(d - (double)DF_GPS_INVALID_COORDINATE) <= 0.001)
	{
		out.p[0] = 0;
		return dd_string_make(out.p, 0);
	}
	char buf[48];
	const int len = snprintf(buf, sizeof buf, "%.5f", d);
	if (len <= 0)
	{
		out.p[0] = 0;
		return dd_string_make(out.p, 0);
	}
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, (size_t)len));
}

dd_string df_format_gps_pair(double lat, double lon, dd_slice_u8 out)
{
	LD_CHECK(out.p != NULL && out.len > 0);
	if (df_gps_equiv(lat, (double)DF_GPS_INVALID_COORDINATE) || df_gps_equiv(lon, (double)DF_GPS_INVALID_COORDINATE))
	{
		out.p[0] = 0;
		return dd_string_make(out.p, 0);
	}
	char buf[64];
	const int len = snprintf(buf, sizeof buf, "%.5f,%.5f", lat, lon);
	if (len <= 0)
	{
		out.p[0] = 0;
		return dd_string_make(out.p, 0);
	}
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, (size_t)len));
}

dd_string df_format_streams(int32_t s, dd_slice_u8 out)
{
	LD_CHECK(out.p != NULL && out.len > 0);
	char buf[32];
	const int len = snprintf(buf, sizeof buf, "%" PRId32, s);
	if (len <= 0)
	{
		out.p[0] = 0;
		return dd_string_make(out.p, 0);
	}
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, (size_t)len));
}

dd_string df_format_hdr(df_hdr_kind v)
{
	switch (v)
	{
	case DF_HDR_PQ: return df_cs("PQ");
	case DF_HDR_HLG: return df_cs("HLG");
	case DF_HDR_GAIN_MAP: return df_cs("gain map");
	case DF_HDR_NONE: return df_cs("");
	}
	return df_cs("");
}

dd_string df_format_bit_depth(int32_t v, dd_slice_u8 out)
{
	LD_CHECK(out.p != NULL && out.len > 0);
	if (v <= 0)
	{
		out.p[0] = 0;
		return dd_string_make(out.p, 0);
	}
	char buf[32];
	const int len = snprintf(buf, sizeof buf, "%" PRId32 "bit", v);
	if (len <= 0)
	{
		out.p[0] = 0;
		return dd_string_make(out.p, 0);
	}
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, (size_t)len));
}

dd_string df_format_frame_rate(double v, dd_slice_u8 out)
{
	LD_CHECK(out.p != NULL && out.len > 0);
	if (!(v > 0.0) || v > 100000.0)
	{
		out.p[0] = 0;
		return dd_string_make(out.p, 0);
	}

	const int64_t hundredths = txt_number_round64(v * 100.0);
	const int64_t whole = hundredths / 100;
	const int64_t fraction = hundredths % 100;

	uint8_t sep_buf[16];
	const dd_string sep = locale_decimal_sep(dd_slice_of(sep_buf, sizeof sep_buf));
	char sep_c[16];
	const size_t sep_n = sep.len < sizeof(sep_c) - 1 ? sep.len : sizeof(sep_c) - 1;
	memcpy(sep_c, sep.p, sep_n);
	sep_c[sep_n] = 0;

	char buf[64];
	int len = 0;
	if (fraction == 0)
	{
		len = snprintf(buf, sizeof buf, "%" PRId64 "fps", whole);
	}
	else if (fraction % 10 == 0)
	{
		len = snprintf(buf, sizeof buf, "%" PRId64 "%s%" PRId64 "fps", whole, sep_c, fraction / 10);
	}
	else
	{
		len = snprintf(buf, sizeof buf, "%" PRId64 "%s%02" PRId64 "fps", whole, sep_c, fraction);
	}
	if (len <= 0)
	{
		out.p[0] = 0;
		return dd_string_make(out.p, 0);
	}
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, (size_t)len));
}

dd_string df_format_bit_rate(int64_t br, dd_slice_u8 out)
{
	LD_CHECK(out.p != NULL && out.len > 0);
	const int64_t kb = INT64_C(1024);
	const int64_t mb = kb * INT64_C(1024);
	const int64_t gb = mb * INT64_C(1024);

	const char* units = "kbit/s";
	int64_t div = kb;
	int64_t i = br;

	if (i >= gb)
	{
		div = gb;
		units = "Gbit/s";
	}
	else if (i >= mb)
	{
		div = mb;
		units = "Mbit/s";
	}

	if (i < kb)
	{
		i = kb;
	}

	const int32_t n = (int32_t)(i / div);
	const int32_t r = (int32_t)(i * 10 / div % 10);

	uint8_t sep_buf[16];
	const dd_string sep = locale_decimal_sep(dd_slice_of(sep_buf, sizeof sep_buf));
	char sep_c[16];
	const size_t sep_n = sep.len < sizeof(sep_c) - 1 ? sep.len : sizeof(sep_c) - 1;
	memcpy(sep_c, sep.p, sep_n);
	sep_c[sep_n] = 0;

	char buf[64];
	const int len = snprintf(buf, sizeof buf, "%" PRId32 "%s%" PRId32 " %s", n, sep_c, r, units);
	if (len <= 0)
	{
		out.p[0] = 0;
		return dd_string_make(out.p, 0);
	}
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, (size_t)len));
}

dd_string df_format_audio_sample_rate(uint32_t v, dd_slice_u8 out)
{
	LD_CHECK(out.p != NULL && out.len > 0);
	if (v == 0)
	{
		out.p[0] = 0;
		return dd_string_make(out.p, 0);
	}

	const uint32_t remainder = (v % 1000u) / 100u;
	const uint32_t khz = v / 1000u;

	char buf[48];
	int len = 0;
	if (v > 1000u && remainder == 0)
	{
		len = snprintf(buf, sizeof buf, "%" PRIu32 "kHz", khz);
	}
	else if (v > 1000u)
	{
		uint8_t sep_buf[16];
		const dd_string sep = locale_decimal_sep(dd_slice_of(sep_buf, sizeof sep_buf));
		char sep_c[16];
		const size_t sep_n = sep.len < sizeof(sep_c) - 1 ? sep.len : sizeof(sep_c) - 1;
		memcpy(sep_c, sep.p, sep_n);
		sep_c[sep_n] = 0;
		len = snprintf(buf, sizeof buf, "%" PRIu32 "%s%" PRIu32 "kHz", khz, sep_c, remainder);
	}
	else
	{
		len = snprintf(buf, sizeof buf, "%" PRIu32 "Hz", v);
	}

	if (len <= 0)
	{
		out.p[0] = 0;
		return dd_string_make(out.p, 0);
	}
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, (size_t)len));
}

dd_string df_format_audio_sample_type(df_audio_sample_t v)
{
	switch (v)
	{
	case DF_AUDIO_SAMPLE_NONE: return df_cs("none");
	case DF_AUDIO_SAMPLE_UNSIGNED_8BIT:
	case DF_AUDIO_SAMPLE_UNSIGNED_PLANAR_8BIT: return df_cs("8bit");
	case DF_AUDIO_SAMPLE_SIGNED_16BIT:
	case DF_AUDIO_SAMPLE_SIGNED_PLANAR_16BIT: return df_cs("16bit");
	case DF_AUDIO_SAMPLE_SIGNED_24BIT: return df_cs("24bit");
	case DF_AUDIO_SAMPLE_SIGNED_32BIT:
	case DF_AUDIO_SAMPLE_SIGNED_PLANAR_32BIT: return df_cs("32bit");
	case DF_AUDIO_SAMPLE_SIGNED_64BIT:
	case DF_AUDIO_SAMPLE_SIGNED_PLANAR_64BIT: return df_cs("64bit");
	case DF_AUDIO_SAMPLE_SIGNED_FLOAT:
	case DF_AUDIO_SAMPLE_PLANAR_FLOAT: return df_cs("float");
	case DF_AUDIO_SAMPLE_SIGNED_DOUBLE:
	case DF_AUDIO_SAMPLE_PLANAR_DOUBLE: return df_cs("double");
	}
	return df_cs("");
}

dd_string df_format_audio_channels(int32_t v, dd_slice_u8 out)
{
	LD_CHECK(out.p != NULL && out.len > 0);
	switch (v)
	{
	case 1: return df_text_copy(out, df_cs("mono"));
	case 2: return df_text_copy(out, df_cs("stereo"));
	case 3: return df_text_copy(out, df_cs("3.0 surround"));
	case 4: return df_text_copy(out, df_cs("quad"));
	case 5: return df_text_copy(out, df_cs("5.0 surround"));
	case 6: return df_text_copy(out, df_cs("5.1 surround"));
	case 8: return df_text_copy(out, df_cs("7.1 surround"));
	default:
	{
		char buf[48];
		const int len = snprintf(buf, sizeof buf, "%" PRId32 " channels", v);
		if (len <= 0)
		{
			out.p[0] = 0;
			return dd_string_make(out.p, 0);
		}
		return df_text_copy(out, dd_string_make((const uint8_t*)buf, (size_t)len));
	}
	}
}

dd_string df_format_f_num(double d, dd_slice_u8 out)
{
	LD_CHECK(out.p != NULL && out.len > 0);
	char buf[48];
	const int len = snprintf(buf, sizeof buf, "f/%.1f", d);
	if (len <= 0)
	{
		out.p[0] = 0;
		return dd_string_make(out.p, 0);
	}
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, (size_t)len));
}

dd_string df_format_dimensions(ld_size v, dd_slice_u8 out)
{
	LD_CHECK(out.p != NULL && out.len > 0);
	char buf[48];
	const int len = snprintf(buf, sizeof buf, "%" PRId32 "x%" PRId32, v.width, v.height);
	if (len <= 0)
	{
		out.p[0] = 0;
		return dd_string_make(out.p, 0);
	}
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, (size_t)len));
}

dd_string df_format_track(int32_t disk, int32_t track, dd_slice_u8 out)
{
	if (track <= 0) return df_string_empty();
	const df_fmt_arg numbers[] = {df_arg_int(disk), df_arg_int(track)};
	return disk > 0 ? df_format(df_cs("{}:{}"), (df_fmt_args){numbers, 2}, out)
	                : df_format(df_cs("{}"), (df_fmt_args){&numbers[1], 1}, out);
}

dd_string df_format_video_resolution(ld_size vv)
{
	const ld_size v = vv.height > vv.width ? (ld_size){vv.height, vv.width} : vv;

	if (v.width == 7680 && v.height == 4320) return df_cs("8K");
	if (v.width == 4096) return df_cs("4K");
	if (v.width == 3840 && v.height == 2160) return df_cs("2160p-UHD");
	if (v.width == 2048) return df_cs("2K");
	if (v.width == 1920 && v.height == 1200) return df_cs("WUXGA");
	if (v.width == 2560 && v.height == 1440) return df_cs("1440p");
	if (v.width == 1920 && v.height == 1080) return df_cs("1080p");
	if (v.width == 1280 && v.height == 720) return df_cs("720p");
	if (v.width == 854 && v.height == 480) return df_cs("480p");
	if (v.width == 640 && v.height == 360) return df_cs("360p");
	if (v.width == 426 && v.height == 240) return df_cs("240p");
	if (v.width == 480 && v.height == 360) return df_cs("360p");
	if (v.width == 320 && v.height == 240) return df_cs("240p");
	if (v.width == 320 && v.height == 180) return df_cs("180p");
	if (v.width == 256 && v.height == 144) return df_cs("144p");
	if (v.width == 176 && v.height == 144) return df_cs("144p");
	if (v.width == 160 && v.height == 120) return df_cs("120p");

	return df_cs("");
}

dd_string df_format_pixels(ld_size v, df_file_type_ref ft, dd_slice_u8 out)
{
	LD_CHECK(out.p != NULL && out.len > 0);
	if (ld_size_is_empty(v))
	{
		return df_text_copy(out, df_tt(DF_T_RESOLUTION_NONE));
	}

	if (ft != NULL && df_file_type_has_trait(ft, DF_FILE_TRAIT_AV))
	{
		const dd_string video_res = df_format_video_resolution(v);
		if (video_res.len != 0)
		{
			return df_text_copy(out, video_res);
		}
	}

	if (ft != NULL && df_file_type_has_trait(ft, DF_FILE_TRAIT_BITMAP))
	{
		if (v.width <= 128 && v.height <= 128)
		{
			return df_text_copy(out, df_tt(DF_T_PIXELS_ICON));
		}

		const double mp = ((double)v.width * (double)v.height) / 1000000.0;
		if (mp < 0.5)
		{
			return df_text_copy(out, df_tt(DF_T_PIXELS_SMALL));
		}

		char buf[32];
		const int len = mp >= 2.0 ? snprintf(buf, sizeof buf, "%" PRId32 "mp", txt_number_round32(mp))
		                          : snprintf(buf, sizeof buf, "%1.1fmp", mp);
		if (len <= 0)
		{
			out.p[0] = 0;
			return dd_string_make(out.p, 0);
		}
		return df_text_copy(out, dd_string_make((const uint8_t*)buf, (size_t)len));
	}

	return df_format_dimensions(v, out);
}

dd_string df_format_duration(int32_t seconds, dd_slice_u8 out)
{
	LD_CHECK(out.p != NULL && out.len > 0);
	size_t len = 0;
	const dd_slice_u8 writable = {out.p, out.len - 1};
	if (txt_str_format_seconds(seconds, writable, &len) == DD_OK)
	{
		out.p[len] = 0;
		return dd_string_make(out.p, len);
	}
	out.p[0] = 0;
	return dd_string_make(out.p, 0);
}

dd_string df_format_date(int64_t instant, dd_slice_u8 out)
{
	LD_CHECK(out.p != NULL && out.len > 0);
	if (!df_date_is_valid(instant))
	{
		out.p[0] = 0;
		return dd_string_make(out.p, 0);
	}
	const txt_day d = txt_date_to_day((txt_date){(uint64_t)instant});
	char buf[48];
	const int len = (d.hour == 0 && d.minute == 0 && d.second == 0)
	                    ? snprintf(buf, sizeof buf, "%04" PRId32 "-%02" PRId32 "-%02" PRId32, d.year, d.month, d.day)
	                    : snprintf(buf, sizeof buf,
	                               "%04" PRId32 "-%02" PRId32 "-%02" PRId32 " %02" PRId32 ":%02" PRId32 ":%02" PRId32,
	                               d.year, d.month, d.day, d.hour, d.minute, d.second);
	if (len <= 0)
	{
		out.p[0] = 0;
		return dd_string_make(out.p, 0);
	}
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, (size_t)len));
}

/* ---- Token replacement & library captions -------------------------------------------------------------------- */

static dd_string text_or_default(dd_string text, dd_string def)
{
	return text.len == 0 ? def : text;
}

typedef struct replace_tokens_ctx
{
	const df_item_metadata* md;
	dd_string name;
	int64_t created;
} replace_tokens_ctx;

static dd_status substitute_token(void* ctx_in, dd_string token_in, txt_str_out* out)
{
	const replace_tokens_ctx* ctx = (const replace_tokens_ctx*)ctx_in;
	const df_item_metadata* md = ctx->md;
	const df_item_details* details = df_item_details_of(md);
	const dd_string unknown = df_tt(DF_T_UNKNOWN);

	uint8_t lower_buf[128];
	size_t lower_len = 0;
	if (txt_lower_string(token_in, dd_slice_of(lower_buf, sizeof lower_buf), &lower_len) != DD_OK)
	{
		txt_str_out_add(out, unknown);
		return DD_OK;
	}
	const dd_string token = dd_string_make(lower_buf, lower_len);
	const bool created_valid = df_date_is_valid(ctx->created);
	const txt_day cday = created_valid ? txt_date_to_day((txt_date){(uint64_t)ctx->created}) : (txt_day){0};

	if (dd_string_eq(token, df_cs("name")) || dd_string_eq(token, df_cs("file")) ||
	    dd_string_eq(token, df_cs("filename")))
	{
		txt_str_out_add(out, ctx->name);
	}
	else if (dd_string_eq(token, df_cs("created")) || dd_string_eq(token, df_cs("created.date")))
	{
		if (created_valid)
		{
			char buf[24];
			const int len = snprintf(buf, sizeof buf, "%04" PRId32 "-%02" PRId32 "-%02" PRId32, cday.year, cday.month,
			                         cday.day);
			txt_str_out_add(out, dd_string_make((const uint8_t*)buf, (size_t)len));
		}
		else
		{
			txt_str_out_add(out, unknown);
		}
	}
	else if (dd_string_eq(token, df_cs("year")) || dd_string_eq(token, df_cs("created.year")))
	{
		if (md != NULL && md->year != 0)
		{
			char buf[16];
			const int len = snprintf(buf, sizeof buf, "%u", (unsigned int)md->year);
			txt_str_out_add(out, dd_string_make((const uint8_t*)buf, (size_t)len));
		}
		else if (created_valid)
		{
			char buf[16];
			const int len = snprintf(buf, sizeof buf, "%04" PRId32, cday.year);
			txt_str_out_add(out, dd_string_make((const uint8_t*)buf, (size_t)len));
		}
		else
		{
			txt_str_out_add(out, unknown);
		}
	}
	else if (dd_string_eq(token, df_cs("month")) || dd_string_eq(token, df_cs("created.month")))
	{
		if (created_valid)
		{
			char buf[16];
			const int len = snprintf(buf, sizeof buf, "%02" PRId32, cday.month);
			txt_str_out_add(out, dd_string_make((const uint8_t*)buf, (size_t)len));
		}
		else
		{
			txt_str_out_add(out, unknown);
		}
	}
	else if (dd_string_eq(token, df_cs("month.text")))
	{
		txt_str_out_add(out, created_valid ? txt_month_name(df_words(), cday.month, true) : unknown);
	}
	else if (dd_string_eq(token, df_cs("month.short")))
	{
		txt_str_out_add(out, created_valid ? txt_month_short_name(df_words(), cday.month, true) : unknown);
	}
	else if (dd_string_eq(token, df_cs("day")) || dd_string_eq(token, df_cs("created.day")))
	{
		if (created_valid)
		{
			char buf[16];
			const int len = snprintf(buf, sizeof buf, "%02" PRId32, cday.day);
			txt_str_out_add(out, dd_string_make((const uint8_t*)buf, (size_t)len));
		}
		else
		{
			txt_str_out_add(out, unknown);
		}
	}
	else if (md != NULL)
	{
		if (dd_string_eq(token, df_cs("artist")))
		{
			const dd_string a = df_interned_text(details->album_artist).len == 0
			                        ? df_interned_text(details->artist)
			                        : df_interned_text(details->album_artist);
			txt_str_out_add(out, text_or_default(a, unknown));
		}
		else if (dd_string_eq(token, df_cs("album")))
		{
			txt_str_out_add(out, text_or_default(df_interned_text(details->album), unknown));
		}
		else if (dd_string_eq(token, df_cs("show")))
		{
			txt_str_out_add(out, text_or_default(df_interned_text(details->show), unknown));
		}
		else if (dd_string_eq(token, df_cs("season")))
		{
			if (details->season != 0 || !df_xy16_is_null(details->episode) || md->is_special)
			{
				char buf[16];
				const int len = snprintf(buf, sizeof buf, "%02u", (unsigned int)details->season);
				txt_str_out_add(out, dd_string_make((const uint8_t*)buf, (size_t)len));
			}
			else
			{
				txt_str_out_add(out, unknown);
			}
		}
		else if (dd_string_eq(token, df_cs("episode")))
		{
			if (!df_xy16_is_null(details->episode))
			{
				char buf[16];
				const int len = snprintf(buf, sizeof buf, "%02d", (int)details->episode.x);
				txt_str_out_add(out, dd_string_make((const uint8_t*)buf, (size_t)len));
			}
			else if (md->is_special)
			{
				txt_str_out_add(out, df_cs("00"));
			}
			else
			{
				txt_str_out_add(out, unknown);
			}
		}
		else if (dd_string_eq(token, df_cs("country")))
		{
			txt_str_out_add(out, text_or_default(df_interned_text(md->location_country), unknown));
		}
		else if (dd_string_eq(token, df_cs("rating")))
		{
			if (md->rating > 0)
			{
				char buf[16];
				const int len = snprintf(buf, sizeof buf, "%d", (int)md->rating);
				txt_str_out_add(out, dd_string_make((const uint8_t*)buf, (size_t)len));
			}
			else
			{
				txt_str_out_add(out, unknown);
			}
		}
		else if (dd_string_eq(token, df_cs("tags")))
		{
			df_tag_set tags;
			df_tag_set_init(&tags);
			(void)df_tag_set_parse(&tags, df_interned_text(md->tags)); /* best-effort formatting */
			if (df_tag_set_is_empty(&tags))
			{
				txt_str_out_add(out, unknown);
			}
			else
			{
				uint8_t tbuf[DF_LINE_CAP];
				txt_str_out_add(out, df_tag_set_to_string(&tags, df_cs(", "), false, dd_slice_of(tbuf, sizeof tbuf)));
			}
			df_tag_set_free(&tags);
		}
		else
		{
			txt_str_out_add(out, text_or_default(df_item_metadata_format(md, token), unknown));
		}
	}
	else
	{
		txt_str_out_add(out, unknown);
	}

	return DD_OK;
}

dd_string df_replace_tokens(dd_string name_template, const df_item_metadata* md, dd_string name, int64_t created,
                            dd_slice_u8 out)
{
	LD_CHECK(out.p != NULL && out.len > 0);
	replace_tokens_ctx ctx = {md, name, created};
	size_t len = 0;
	const dd_slice_u8 writable = {out.p, out.len - 1};
	if (txt_str_replace_tokens(name_template, substitute_token, &ctx, writable, &len) == DD_OK)
	{
		out.p[len] = 0;
		return dd_string_make(out.p, len);
	}
	out.p[0] = 0;
	return dd_string_make(out.p, 0);
}

dd_string df_episode_label(const df_item_metadata* md)
{
	const df_item_details* md_details = df_item_details_of(md);
	char buf[48];
	if (md->is_special)
	{
		const int len = snprintf(buf, sizeof buf, "S%02uE00", (unsigned int)md_details->season);
		return df_intern(dd_string_make((const uint8_t*)buf, (size_t)len));
	}

	if (!df_xy16_is_null(md_details->episode))
	{
		int len = 0;
		if (md_details->season != 0)
		{
			len = snprintf(buf, sizeof buf, "S%02uE%02d", (unsigned int)md_details->season, (int)md_details->episode.x);
		}
		else if (md_details->episode.y != 0)
		{
			len = snprintf(buf, sizeof buf, "%d / %d", (int)md_details->episode.x, (int)md_details->episode.y);
		}
		else
		{
			len = snprintf(buf, sizeof buf, "E%02d", (int)md_details->episode.x);
		}
		return df_intern(dd_string_make((const uint8_t*)buf, (size_t)len));
	}

	if (md->kind == DF_MEDIA_KIND_EPISODE)
	{
		const int32_t gcount = df_date_pack_group_count(&md->dates);
		for (int32_t i = 0; i < gcount; ++i)
		{
			if ((df_date_pack_group_sources(&md->dates, i) & DF_DATE_SOURCE_FILE_NAME) != 0)
			{
				const txt_day d = txt_date_to_day((txt_date){(uint64_t)df_date_pack_group_value(&md->dates, i)});
				const int len = snprintf(buf, sizeof buf, "%04" PRId32 "-%02" PRId32 "-%02" PRId32, d.year, d.month,
				                         d.day);
				return df_intern(dd_string_make((const uint8_t*)buf, (size_t)len));
			}
		}

		const int64_t best = df_date_pack_best(&md->dates);
		if (df_date_is_valid(best))
		{
			const txt_day d = txt_date_to_day((txt_date){(uint64_t)best});
			const int len = snprintf(buf, sizeof buf, "%04" PRId32 "-%02" PRId32 "-%02" PRId32, d.year, d.month, d.day);
			return df_intern(dd_string_make((const uint8_t*)buf, (size_t)len));
		}
	}

	return df_cs("");
}

dd_string df_library_caption(const df_item_metadata* md)
{
	if (md->kind == DF_MEDIA_KIND_EPISODE)
	{
		const dd_string episode_name = df_episode_label(md);
		if (episode_name.len == 0) return df_interned_text(md->title);
		if (df_interned_text(md->title).len == 0) return episode_name;

		uint8_t buf[DF_LINE_CAP];
		txt_str_out out = txt_str_out_make(dd_slice_of(buf, sizeof buf));
		txt_str_out_add(&out, episode_name);
		txt_str_out_add(&out, df_cs(" \xC2\xB7 "));
		txt_str_out_add(&out, df_interned_text(md->title));
		return df_intern(txt_str_out_text(&out));
	}

	if (md->kind == DF_MEDIA_KIND_FILM && md->year != 0 && df_interned_text(md->title).len != 0)
	{
		uint8_t buf[DF_LINE_CAP];
		txt_str_out out = txt_str_out_make(dd_slice_of(buf, sizeof buf));
		txt_str_out_add(&out, df_interned_text(md->title));
		char ybuf[16];
		const int ylen = snprintf(ybuf, sizeof ybuf, " (%u)", (unsigned int)md->year);
		txt_str_out_add(&out, dd_string_make((const uint8_t*)ybuf, (size_t)ylen));
		return df_intern(txt_str_out_text(&out));
	}

	return df_interned_text(md->title);
}
