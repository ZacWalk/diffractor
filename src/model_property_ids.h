// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the id of every property key, generated from the C++ model_property.cpp's prop::key definitions by
// gen_spine.py: prop::NAME became DF_PROP_NAME. An id is the key's two-letter code as the C++ held it ('al' is 0x616C),
// because ids are kept in the index database and the search index. The keys' descriptions - names, text, icon, data
// type, style and search bit - are model_property.c's table, in this order.

#ifndef DF_MODEL_PROPERTY_IDS_H
#define DF_MODEL_PROPERTY_IDS_H

typedef enum df_prop_id
{
	DF_PROP_NONE = 0,
	DF_PROP_ALBUM = 0x616C,                        /* 'al' */
	DF_PROP_SHOW = 0x7377,                         /* 'sw' */
	DF_PROP_SEASON = 0x7373,                       /* 'ss' */
	DF_PROP_EPISODE = 0x6570,                      /* 'ep' */
	DF_PROP_ARTIST = 0x6172,                       /* 'ar' */
	DF_PROP_ALBUM_ARTIST = 0x6161,                 /* 'aa' */
	DF_PROP_AUDIO_CODEC = 0x6163,                  /* 'ac' */
	DF_PROP_BITRATE = 0x6272,                      /* 'br' */
	DF_PROP_CAMERA_MANUFACTURER = 0x6361,          /* 'ca' */
	DF_PROP_CAMERA_MODEL = 0x636D,                 /* 'cm' */
	DF_PROP_AUDIO_CHANNELS = 0x6368,               /* 'ch' */
	DF_PROP_AUDIO_SAMPLE_RATE = 0x7372,            /* 'sr' */
	DF_PROP_AUDIO_SAMPLE_RATE_FULL = 0x7352,       /* 'sR' */
	DF_PROP_AUDIO_SAMPLE_TYPE = 0x7361,            /* 'sa' */
	DF_PROP_LOCATION_PLACE = 0x6369,               /* 'ci' */
	DF_PROP_COMMENT = 0x6374,                      /* 'ct' */
	DF_PROP_DESCRIPTION = 0x6465,                  /* 'de' */
	DF_PROP_COMPOSER = 0x636F,                     /* 'co' */
	DF_PROP_COPYRIGHT_CREDIT = 0x6364,             /* 'cd' */
	DF_PROP_COPYRIGHT_SOURCE = 0x6373,             /* 'cs' */
	DF_PROP_COPYRIGHT_CREATOR = 0x6363,            /* 'cc' */
	DF_PROP_COPYRIGHT_NOTICE = 0x6370,             /* 'cp' */
	DF_PROP_COPYRIGHT_URL = 0x6377,                /* 'cw' */
	DF_PROP_LOCATION_COUNTRY = 0x636E,             /* 'cn' */
	DF_PROP_CREATED_EXIF = 0x0063,                 /* 'c' */
	DF_PROP_CREATED_DIGITIZED = 0x637A,            /* 'cz' */
	DF_PROP_CREATED_UTC = 0x6375,                  /* 'cu' */
	DF_PROP_DATES_PACKED = 0x6470,                 /* 'dp' */
	DF_PROP_DISK_NUM = 0x646B,                     /* 'dk' */
	DF_PROP_DIMENSIONS = 0x6469,                   /* 'di' */
	DF_PROP_DURATION = 0x6475,                     /* 'du' */
	DF_PROP_ENCODER = 0x656E,                      /* 'en' */
	DF_PROP_ENCODING_TOOL = 0x6573,                /* 'es' */
	DF_PROP_EXPOSURE_TIME = 0x6574,                /* 'et' */
	DF_PROP_F_NUMBER = 0x6673,                     /* 'fs' */
	DF_PROP_FOCAL_LENGTH = 0x666C,                 /* 'fl' */
	DF_PROP_FOCAL_LENGTH_35MM_EQUIVALENT = 0x6633, /* 'f3' */
	DF_PROP_PIXEL_FORMAT = 0x7066,                 /* 'pf' */
	DF_PROP_GENRE = 0x676E,                        /* 'gn' */
	DF_PROP_ISO_SPEED = 0x6973,                    /* 'is' */
	DF_PROP_LATITUDE = 0x6C78,                     /* 'lx' */
	DF_PROP_ALTITUDE = 0x6C61,                     /* 'la' */
	DF_PROP_GPS_SPEED = 0x6C76,                    /* 'lv' */
	DF_PROP_LENS = 0x6C6D,                         /* 'lm' */
	DF_PROP_LONGITUDE = 0x6C79,                    /* 'ly' */
	DF_PROP_MEDIA_CATEGORY = 0x6D63,               /* 'mc' */
	DF_PROP_MEGAPIXELS = 0x6D70,                   /* 'mp' */
	DF_PROP_MODIFIED = 0x006D,                     /* 'm' */
	DF_PROP_ORIENTATION = 0x6F72,                  /* 'or' */
	DF_PROP_PUBLISHER = 0x7062,                    /* 'pb' */
	DF_PROP_PERFORMER = 0x706D,                    /* 'pm' */
	DF_PROP_RATING = 0x7274,                       /* 'rt' */
	DF_PROP_FILE_SIZE = 0x0073,                    /* 's' */
	DF_PROP_LOCATION_STATE = 0x7374,               /* 'st' */
	DF_PROP_STREAMS = 0x736D,                      /* 'sm' */
	DF_PROP_SYNOPSIS = 0x7379,                     /* 'sy' */
	DF_PROP_TAG = 0x7467,                          /* 'tg' */
	DF_PROP_TITLE = 0x7474,                        /* 'tt' */
	DF_PROP_TRACK_NUM = 0x7472,                    /* 'tr' */
	DF_PROP_VIDEO_CODEC = 0x7663,                  /* 'vc' */
	DF_PROP_YEAR = 0x7972,                         /* 'yr' */
	DF_PROP_UNIQUE_ID = 0x6964,                    /* 'id' */
	DF_PROP_FILE_NAME = 0x666E,                    /* 'fn' */
	DF_PROP_RAW_FILE_NAME = 0x7266,                /* 'rf' */
	DF_PROP_SYSTEM = 0x7365,                       /* 'se' */
	DF_PROP_GAME = 0x676D,                         /* 'gm' */
	DF_PROP_CRC32C = 0x6372,                       /* 'cr' */
	DF_PROP_LABEL = 0x6C62,                        /* 'lb' */
	DF_PROP_DOC_ID = 0x6969,                       /* 'ii' */
	DF_PROP_PANORAMA = 0x706A,                     /* 'pj' */
	DF_PROP_COLOR_PROFILE = 0x636C,                /* 'cl' */
	DF_PROP_HDR = 0x6864,                          /* 'hd' */
	DF_PROP_BIT_DEPTH = 0x6264,                    /* 'bd' */
	DF_PROP_FRAME_RATE = 0x6672,                   /* 'fr' */
	DF_PROP_CONTENTS = 0x6C73,                     /* 'ls' */
	DF_PROP_PICTURE_FLAGS = 0x7061,                /* 'pa' */
	DF_PROP_PERSON = 0x7065,                       /* 'pe' */
	DF_PROP_FACE_REGIONS = 0x6678,                 /* 'fx' */
	DF_PROP_ICC_PROFILE = 0x6970,                  /* 'ip' */
	DF_PROP_COLOUR_CODING = 0x6367,                /* 'cg' */
} df_prop_id;

enum
{
	DF_PROP_KEY_COUNT = 80 /* the keys above, DF_PROP_NONE aside */
};

#endif
