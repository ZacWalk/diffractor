// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Core file operations and format handling. Coordinates format detection, metadata extraction,
// image loading/saving, and file type classification for photos, videos, and archives.

#ifndef DF_FILES_H
#define DF_FILES_H

#include "crypto.h"
#include "df_base.h"
#include "model_dates.h"
#include "model_faces.h"
#include "model_location.h"
#include "model_property.h"
#include "model_tags.h"
#include "util_interfaces.h"

#include "libdesktop/draw/surface.h"
#include "libdesktop/platform/clipboard.h"
#include "libdesktop/platform/dialogs.h"
#include "libdesktop/sys/file.h"

#include "lib64/listing.h"

#include "libfiles/base.h"
#include "libfiles/decode.h"
#include "libfiles/encode.h"
#include "libfiles/exif.h"
#include "libfiles/hdr.h"
#include "libfiles/identify.h"
#include "libfiles/media.h"
#include "libfiles/pixels.h"
#include "libfiles/properties.h"
#include "libfiles/scan.h"
#include "libfiles/types.h"
#include "libfiles/xmp.h"

#ifdef __cplusplus
extern "C"
{
#endif

struct df_av_media_info;
struct df_av_scaler;
struct df_av_edits;
struct df_files;
struct df_file_scan_result;

/* ---- Group key types and encoded images ---------------------------------------------------------------------- */

typedef enum df_group_key_type
{
	DF_GROUP_KEY_FOLDER = 1u << 0,
	DF_GROUP_KEY_PHOTO = 1u << 1,
	DF_GROUP_KEY_VIDEO = 1u << 2,
	DF_GROUP_KEY_AUDIO = 1u << 3,
	DF_GROUP_KEY_GROUPED_VALUE = 1u << 4,
	DF_GROUP_KEY_GROUPED_NO_VALUE = 1u << 5,
	DF_GROUP_KEY_ARCHIVE = 1u << 6,
	DF_GROUP_KEY_RETRO = 1u << 7,
	DF_GROUP_KEY_OTHER = 1u << 8
} df_group_key_type;

/* The formats Diffractor keeps an encoded picture in: a file's own bytes shown without re-encoding, a thumbnail,
   an encode's output. */
typedef enum df_image_format
{
	DF_IMAGE_FORMAT_UNKNOWN = 0,
	DF_IMAGE_FORMAT_JPEG,
	DF_IMAGE_FORMAT_PNG,
	DF_IMAGE_FORMAT_WEBP,
	DF_IMAGE_FORMAT_JXL,
	DF_IMAGE_FORMAT_AVIF
} df_image_format;

/* An encoded picture - its bytes, the size and orientation they decode to, and their format - shared between threads
   as one immutable df_shared block (the encoded bytes follow the header). Written by its maker until shared, then
   immutable. */
typedef struct df_encoded_image
{
	df_shared shared; /* kind DF_SHARED_ENCODED_IMAGE */
	size_t len;
	ld_size dimensions;
	df_image_format format;
	dd_orientation orientation;
	/* len bytes follow */
} df_encoded_image;

/* Allocates a df_encoded_image copying data, refs 1. Returns NULL when refused. Any thread. */
df_encoded_image* df_encoded_image_make(dd_view_u8 data, ld_size dimensions, df_image_format format,
                                        dd_orientation orientation);

const df_encoded_image* df_encoded_image_retain(const df_encoded_image* image);
void df_encoded_image_release(const df_encoded_image* image);

/* View over the encoded bytes of image (empty if image is NULL). Valid while image is retained. */
dd_view_u8 df_encoded_image_data(const df_encoded_image* image);

static inline bool df_encoded_image_is_empty(const df_encoded_image* i)
{
	return i == NULL || i->format == DF_IMAGE_FORMAT_UNKNOWN || i->len == 0 || i->dimensions.width == 0 ||
	       i->dimensions.height == 0;
}

static inline bool df_encoded_image_is_valid(const df_encoded_image* i)
{
	return !df_encoded_image_is_empty(i);
}

static inline bool df_encoded_image_is_jpeg(const df_encoded_image* i)
{
	return i != NULL && i->format == DF_IMAGE_FORMAT_JPEG;
}

/* Returns the canonical extension without dot ("jpg", "png", "webp", "jxl", "avif") for f. Static storage. */
dd_string df_image_format_extension(df_image_format f);

/* Returns display name ("JPEG", "PNG", "WEBP", "JXL", "AVIF", "Unknown") for f. Static storage. */
dd_string df_image_format_to_string(df_image_format f);

/* ---- Media name properties ----------------------------------------------------------------------------------- */

typedef struct df_media_name_props
{
	char show[DF_LINE_CAP];
	char title[DF_LINE_CAP];
	int32_t season;
	int32_t episode;
	int32_t episode_of;
	int32_t year;
	/* An episode marker was found, so an episode of 0 is a special (S03E00) rather than no episode. */
	bool has_episode;
	/* The name carries a release tag - a resolution, codec, disc or broadcast source, or a frame size - so it
	   names a download rather than a recording of the user's own. */
	bool is_release;
	/* A dated episode (Show.2024.01.07) aired on this day of `year`. */
	int32_t aired_month;
	int32_t aired_day;
} df_media_name_props;

/* ---- File traits, groups, types, and tools ------------------------------------------------------------------- */

typedef uint32_t df_file_traits;

enum
{
	DF_FILE_TRAIT_NONE = 0,
	DF_FILE_TRAIT_RAW = 1u << 0,
	DF_FILE_TRAIT_EMBEDDED_XMP = 1u << 1,
	/* A metadata-only edit that fits the space the file holds is patched where the file lies; one that
	   does not is staged. */
	DF_FILE_TRAIT_IN_PLACE_METADATA = 1u << 2,
	DF_FILE_TRAIT_NO_METADATA_GROUPING = 1u << 3,
	DF_FILE_TRAIT_DISK_IMAGE = 1u << 4,
	DF_FILE_TRAIT_TEXT = 1u << 5,
	DF_FILE_TRAIT_VISUALIZE_AUDIO = 1u << 6,
	DF_FILE_TRAIT_PREVIEW_VIDEO = 1u << 7,
	DF_FILE_TRAIT_CACHE_METADATA = 1u << 8,
	DF_FILE_TRAIT_ZOOM = 1u << 9,
	DF_FILE_TRAIT_HIDE_OVERLAYS = 1u << 12,
	DF_FILE_TRAIT_THUMBNAIL = 1u << 13,
	DF_FILE_TRAIT_MUSIC_METADATA = 1u << 15,
	DF_FILE_TRAIT_VIDEO_METADATA = 1u << 16,
	DF_FILE_TRAIT_PHOTO_METADATA = 1u << 17,
	DF_FILE_TRAIT_EDIT = 1u << 18,
	DF_FILE_TRAIT_AV = 1u << 20,
	DF_FILE_TRAIT_BITMAP = 1u << 21,
	DF_FILE_TRAIT_ARCHIVE = 1u << 22,
	DF_FILE_TRAIT_COMMODORE = 1u << 23,
	/* A tune lib64 plays: the player reads it through av_sid's WAV stream rather than opening the file. */
	DF_FILE_TRAIT_SID_TUNE = 1u << 24,

	/* Upper bound on a decodable image edge. Header fields are attacker-controlled, so this
	   bounds allocations and keeps width * height * bytes_per_pixel well inside 32 bits. */
	DF_MAX_IMAGE_DIMENSION = 65535,

	DF_FILE_GROUP_MAX_COUNT = 7,
	DF_FILE_GROUP_MAX_SIDECARS = 16
};

typedef struct df_file_tool
{
	dd_string exe;         /* interned */
	dd_string invoke_text; /* interned */
	dd_string text;        /* interned */
	dd_string extensions;  /* interned */
	dd_string group;       /* interned */
	dd_string exe_path;    /* interned */
} df_file_tool;

typedef struct df_file_tool_view
{
	const df_file_tool* p;
	size_t len;
} df_file_tool_view;

typedef struct df_file_tool_ref_view
{
	const df_file_tool* const* p;
	size_t len;
} df_file_tool_ref_view;

/* Launches tool on path. Returns false if tool->exe_path is empty or launch fails. Any thread. */
bool df_file_tool_invoke(const df_file_tool* tool, dd_string path);

static inline bool df_file_tool_exists(const df_file_tool* tool)
{
	return tool != NULL && tool->exe_path.len != 0;
}

typedef struct df_file_group
{
	int32_t id;
	dd_string name;
	dd_string plural_name;
	df_group_key_type key;
	uint32_t color; /* 0x00RRGGBB */
	df_icon icon;
	df_file_traits traits;
	dd_string sidecars[DF_FILE_GROUP_MAX_SIDECARS];
	size_t sidecar_count;
} df_file_group;

extern const df_file_group df_file_group_other;
extern const df_file_group df_file_group_folder;
extern const df_file_group df_file_group_photo;
extern const df_file_group df_file_group_video;
extern const df_file_group df_file_group_audio;
extern const df_file_group df_file_group_archive;
extern const df_file_group df_file_group_commodore;

typedef struct df_file_group_ref_view
{
	const df_file_group_ref* p;
	size_t len;
} df_file_group_ref_view;

/* Translates g->name (or g->plural_name when is_plural) into out and returns a view of out. Any thread. */
dd_string df_file_group_display_name(df_file_group_ref g, bool is_plural, dd_slice_u8 out);

static inline uint32_t df_file_group_search_presence_bit(df_file_group_ref g)
{
	return UINT32_C(1) << (uint32_t)(g->id % 8);
}

static inline bool df_file_group_has_trait(df_file_group_ref g, df_file_traits t)
{
	return (g->traits & t) != 0;
}

uint32_t df_file_group_text_color(df_file_group_ref g, uint32_t default_text_color);

typedef struct df_file_type
{
	df_file_group_ref group;
	dd_string extension;
	dd_string text;
	df_file_traits traits;
	df_icon icon;
	dd_string sidecars[DF_FILE_GROUP_MAX_SIDECARS];
	size_t sidecar_count;
	uint32_t index;
} df_file_type;

extern const df_file_type df_file_type_folder;
extern const df_file_type df_file_type_other;

typedef struct df_file_type_ref_view
{
	const df_file_type_ref* p;
	size_t len;
} df_file_type_ref_view;

static inline bool df_file_type_has_trait(df_file_type_ref ft, df_file_traits t)
{
	return (ft->traits & t) != 0 || df_file_group_has_trait(ft->group, t);
}

static inline bool df_file_type_is_media(df_file_type_ref ft)
{
	return df_file_type_has_trait(ft, DF_FILE_TRAIT_BITMAP) || df_file_type_has_trait(ft, DF_FILE_TRAIT_AV);
}

static inline bool df_file_type_can_cache(df_file_type_ref ft)
{
	return df_file_type_has_trait(ft, DF_FILE_TRAIT_CACHE_METADATA);
}

static inline bool df_file_type_is_playable(df_file_type_ref ft)
{
	return df_file_type_has_trait(ft, DF_FILE_TRAIT_AV);
}

static inline bool df_file_type_can_edit(df_file_type_ref ft)
{
	return df_file_type_has_trait(ft, DF_FILE_TRAIT_EDIT);
}

/* The single test for what the photo edit view accepts, so entry, the selector filter
   and save-and-next navigation cannot drift apart. */
static inline bool df_file_type_can_edit_photo(df_file_type_ref ft)
{
	return df_file_type_has_trait(ft, DF_FILE_TRAIT_BITMAP) && df_file_type_can_edit(ft);
}

static inline dd_string df_file_type_display_name(df_file_type_ref ft, bool is_plural, dd_slice_u8 out)
{
	return df_file_group_display_name(ft->group, is_plural, out);
}

static inline uint32_t df_file_type_text_color(df_file_type_ref ft, uint32_t default_text_color)
{
	return df_file_group_text_color(ft->group, default_text_color);
}

/* Creates the default icon thumbnail surface for ft (refs 1). Caller releases with df_image_release. */
df_image* df_file_type_default_thumbnail(df_file_type_ref ft);

/* Fills out (initialized df_array of const df_file_tool*) with extension matches then group matches in config order.
   UI thread. */
dd_status df_file_type_all_tools(df_file_type_ref ft, df_array* out);

/* Comparison is like with like. Two selected files is a cardinality fact, not a claim that the
   pair can be compared, so eligibility reads stable traits only. */
static inline bool df_can_compare_file_types(df_file_type_ref ft1, df_file_type_ref ft2)
{
	if (ft1 == NULL || ft2 == NULL)
	{
		return false;
	}
	const bool both_bitmap = df_file_type_has_trait(ft1, DF_FILE_TRAIT_BITMAP) &&
	                         df_file_type_has_trait(ft2, DF_FILE_TRAIT_BITMAP);
	const bool both_video = df_file_type_has_trait(ft1, DF_FILE_TRAIT_PREVIEW_VIDEO) &&
	                        df_file_type_has_trait(ft2, DF_FILE_TRAIT_PREVIEW_VIDEO);
	const bool both_audio = df_file_type_has_trait(ft1, DF_FILE_TRAIT_VISUALIZE_AUDIO) &&
	                        df_file_type_has_trait(ft2, DF_FILE_TRAIT_VISUALIZE_AUDIO);
	return both_bitmap || both_video || both_audio;
}

typedef struct df_file_map_link
{
	dd_string text; /* interned */
	dd_string url;  /* interned */
} df_file_map_link;

typedef struct df_file_map_link_view
{
	const df_file_map_link* p;
	size_t len;
} df_file_map_link_view;

/* Detached result of reading diffractor-tools.json and locating the configured executables.
   Produced on a worker by df_scan_tools; handed to df_apply_tools on the UI thread. */
typedef struct df_file_tools_result
{
	df_array tools;     /* df_file_tool */
	df_array map_links; /* df_file_map_link */
} df_file_tools_result;

void df_file_tools_result_init(df_file_tools_result* r);
void df_file_tools_result_free(df_file_tools_result* r);

df_file_group_ref df_file_group_from_index(int32_t from_id);
df_file_group_ref df_parse_file_group(dd_string text);

/* Teaches df_parse_file_group the plural and current-language spellings of every media type. Called at
   startup and again whenever a catalog is loaded. UI thread (publishes immutable snapshot for workers). */
void df_register_file_group_spellings(void);

/* Initializes the static file type and group tables once per process. Safe from any thread. */
void df_load_file_types(void);

/* Reads diffractor-tools.json and locates executables into *out. Worker thread. */
void df_scan_tools(df_file_tools_result* out);

/* Publishes tools from result into the module's tables (takes ownership of result's contents). UI thread. */
void df_apply_tools(df_file_tools_result* result);

df_file_group_ref_view df_all_file_groups(void);
df_file_type_ref_view df_all_file_types(void);
df_file_map_link_view df_all_map_links(void);

/* ---- File operation stats & test hooks ----------------------------------------------------------------------- */

typedef enum df_file_op_stat
{
	DF_FILE_OP_READ = 0,
	DF_FILE_OP_PATCH_IN_PLACE,
	DF_FILE_OP_REPLACE,
	DF_FILE_OP_SIDECAR,
	DF_FILE_OP_WRITE_FAILED,
	DF_FILE_OP_COUNT
} df_file_op_stat;

void df_record_file_op(df_file_type_ref ft, df_file_op_stat stat);
void df_log_file_op_summary(void);

void df_files_test_fail_next_webp_chunk(dd_string fourcc);
void df_files_test_set_jpeg_photoshop_resource_cap(size_t bytes);
size_t df_files_test_jpeg_photoshop_resource_cap(void);
void df_files_set_before_update_publish_hook(void (*fn)(void* ctx, dd_string destination), void* ctx);

/* ---- NFO details --------------------------------------------------------------------------------------------- */

typedef enum df_nfo_kind
{
	DF_NFO_NONE = 0,
	DF_NFO_FILM,
	DF_NFO_EPISODE,
	DF_NFO_SHOW,
	DF_NFO_MUSIC_VIDEO
} df_nfo_kind;

typedef struct df_nfo_details
{
	df_nfo_kind type;
	char title[DF_LINE_CAP];
	char show[DF_LINE_CAP];
	char plot[DF_MESSAGE_CAP];
	char genre[DF_LINE_CAP];
	char studio[DF_LINE_CAP];
	int32_t year;
	int32_t season;   /* -1 when unset */
	int32_t episode;  /* -1 when unset */
	int64_t released; /* sys time (wall clock); 0 when unset */
} df_nfo_details;

static inline bool df_nfo_details_is_empty(const df_nfo_details* nfo)
{
	return nfo == NULL || nfo->type == DF_NFO_NONE;
}

/* A df_nfo_details is 12 KB, so these fill the caller's rather than return one: *out is empty when the text, or the
   video, has no media manager's details. */
void df_parse_nfo(dd_string text, df_nfo_details* out);
bool df_is_named_for_its_folder(dd_string stem, dd_string folder);
void df_read_video_nfo(dd_string video_path, df_nfo_details* out);
void df_apply_nfo(df_item_metadata* md, const df_nfo_details* nfo);

/* ---- File scan result ---------------------------------------------------------------------------------------- */

typedef struct df_file_scan_result
{
	lf_image_format format;
	uint32_t width;
	uint32_t height;
	dd_string pixel_format; /* interned */
	lf_picture_format picture;
	dd_orientation orientation;
	bool orientation_applied;
	bool thumbnail_orientation_applied;
	bool animated;
	bool hdr;
	bool gain_map;
	uint8_t colour_primaries;
	uint8_t colour_transfer;
	double frame_rate;
	dd_string contents; /* interned */

	const df_encoded_image* thumbnail_image; /* retained */
	const df_image* thumbnail_surface;       /* retained */
	const df_encoded_image* cover_art;       /* retained */
	const df_encoded_image* full_image;      /* retained */

	const lf_scan_parts* still;
	const dd_allocator* still_alloc;
	bool still_allocated;

	bool has_xmp_packet;
	df_array xmp_packet; /* uint8_t */

	df_metadata_kv_list ffmpeg_metadata;
	df_metadata_kv_list libraw_metadata;

	const lf_media_scan_result* media;
	const dd_allocator* media_alloc;
	bool media_allocated;

	/* Owned (df_alloc()), NULL when the video has no .nfo. Out of line, since scan results are returned by value. */
	df_nfo_details* nfo;

	df_metadata_kv_list structure_metadata;

	int64_t created_utc;   /* sys time, UTC; 0: none */
	int64_t created_local; /* sys time, local wall clock; 0: none */
	df_date_source created_local_source;
	int32_t iso_speed;
	float exposure_time;
	float f_number;
	float focal_length;

	dd_string comment;             /* interned */
	dd_string artist;              /* interned */
	dd_string camera_model;        /* interned */
	dd_string camera_manufacturer; /* interned */
	dd_string video_codec;         /* interned */
	dd_string copyright_notice;    /* interned */
	dd_string title;               /* interned */
	df_array keywords;             /* dd_string, interned */
	df_array windows_categories;   /* dd_string, interned */

	uint32_t nb_streams;
	double duration;

	dd_string audio_codec; /* interned */
	int32_t audio_sample_rate;
	int32_t audio_channels;
	df_audio_sample_t audio_sample_type;
	dd_string bitrate; /* interned */
	df_gps gps;
	uint32_t crc32c;
	bool success;
} df_file_scan_result;

void df_file_scan_result_init(df_file_scan_result* r);
void df_file_scan_result_free(df_file_scan_result* r);

static inline ld_size df_file_scan_result_dimensions(const df_file_scan_result* r)
{
	ld_size s = {(int32_t)r->width, (int32_t)r->height};
	return s;
}

/* Views borrowing from r (valid while r is alive). */
dd_view_u8 df_file_scan_result_exif_bytes(const df_file_scan_result* r);
dd_view_u8 df_file_scan_result_iptc_bytes(const df_file_scan_result* r);
dd_view_u8 df_file_scan_result_xmp_bytes(const df_file_scan_result* r);
dd_view_u8 df_file_scan_result_icc_bytes(const df_file_scan_result* r);
dd_view_u8 df_file_scan_result_photoshop_bytes(const df_file_scan_result* r);
const lf_exif_data* df_file_scan_result_tiff_metadata(const df_file_scan_result* r);

/* Builds lf_embedded_metadata borrowing from r or writing fallback EXIF into fallback (df_array of uint8_t). */
lf_embedded_metadata df_file_scan_result_save_metadata(const df_file_scan_result* r, df_array* fallback);

/* Converts r into *out (plain fixed df_item_metadata). */
void df_file_scan_result_to_props(const df_file_scan_result* r, df_item_metadata* out);

/* Converts only the requested metadata blocks (1=EXIF, 2=IPTC, 4=XMP, 7=ALL) into *out. */
void df_file_scan_result_to_props_flags(const df_file_scan_result* r, uint32_t meta_flags, df_item_metadata* out);

/* Populates info with streams and metadata blocks from r. */
void df_file_scan_result_to_info(const df_file_scan_result* r, struct df_av_media_info* info);

/* Applies reconciled libfiles properties from block/data onto md. */
void df_apply_properties(df_item_metadata* md, const dd_block* block, const lf_properties_data* data);

/* ---- Decode intent, signal, gain map, load result ------------------------------------------------------------ */

typedef enum df_decode_intent
{
	DF_DECODE_INTENT_DISPLAY = 0,
	DF_DECODE_INTENT_THUMBNAIL,
	DF_DECODE_INTENT_EDIT
} df_decode_intent;

typedef struct df_picture_signal
{
	bool has_hdr;
	lf_hdr_description hdr;
	bool narrowed;
	bool tone_mapped;
	bool gain_map;
	df_array profile; /* uint8_t */
} df_picture_signal;

void df_picture_signal_init(df_picture_signal* s);
void df_picture_signal_free(df_picture_signal* s);
dd_status df_picture_signal_copy(df_picture_signal* dst, const df_picture_signal* src);

static inline bool df_picture_signal_is_hdr(const df_picture_signal* s)
{
	return s->has_hdr || s->tone_mapped || s->gain_map;
}

typedef struct df_gain_map_surface
{
	const df_image* pixels; /* retained */
	lf_gain_map_metadata metadata;
} df_gain_map_surface;

void df_gain_map_surface_init(df_gain_map_surface* g);
void df_gain_map_surface_free(df_gain_map_surface* g);
void df_gain_map_surface_copy(df_gain_map_surface* dst, const df_gain_map_surface* src);

typedef enum df_file_load_failure
{
	DF_LOAD_FAILURE_NONE = 0,
	DF_LOAD_FAILURE_UNREADABLE,
	DF_LOAD_FAILURE_TOO_LARGE
} df_file_load_failure;

typedef struct df_file_load_result
{
	bool success;
	bool is_preview;
	df_file_load_failure reason;
	ld_size source_dimensions;
	const df_image* s;         /* retained */
	const df_encoded_image* i; /* retained */
	df_picture_signal signal;
} df_file_load_result;

void df_file_load_result_init(df_file_load_result* r);
void df_file_load_result_free(df_file_load_result* r);
void df_file_load_result_clear(df_file_load_result* r);
dd_status df_file_load_result_copy(df_file_load_result* dst, const df_file_load_result* src);
ld_size df_file_load_result_dimensions(const df_file_load_result* r);

/* Returns a retained df_image (refs 1) for r at scale_hint and intent, or NULL. Caller releases with df_image_release. */
const df_image* df_file_load_result_to_surface(const df_file_load_result* r, ld_size scale_hint, bool can_use_yuv,
                                               const df_cancel* cancel, uint32_t cancel_gen, df_decode_intent intent);

draw_pixel_difference df_file_load_result_calc_pixel_difference(const df_file_load_result* a,
                                                                const df_file_load_result* b);

static inline bool df_file_load_result_is_empty(const df_file_load_result* r)
{
	return r->s == NULL && df_encoded_image_is_empty(r->i);
}

static inline dd_orientation df_file_load_result_orientation(const df_file_load_result* r)
{
	if (r->success)
	{
		if (df_encoded_image_is_valid(r->i))
		{
			return r->i->orientation;
		}
		if (r->s != NULL)
		{
			return r->s->orientation;
		}
	}
	return DD_ORIENTATION_NONE;
}

static inline bool df_file_load_result_is_jpeg(const df_file_load_result* r)
{
	return r->success && df_encoded_image_is_jpeg(r->i);
}

/* Copies loaded to the system clipboard as PNG/DIB. UI thread. */
dd_status df_clipboard_set_loaded_image(const df_file_load_result* loaded);
pf_clip_data df_clipboard_image_of(const df_file_load_result* loaded);

/* ---- Encode params, rescan spec, file op/update results ------------------------------------------------------ */

typedef struct df_file_encode_params
{
	int32_t jpeg_save_quality;
	bool webp_lossless;
	int32_t webp_quality;
	bool webp_lossy_alpha;
	bool webp_fast;
	bool jxl_lossless;
	int32_t jxl_quality;
	bool avif_lossless;
	int32_t avif_quality;
	int32_t avif_bit_depth;
	bool has_hdr;
	lf_hdr_description hdr;
	bool has_gain_map;
	df_gain_map_surface gain_map;
	dd_view_u8 jpeg_source;
	bool reencode;
} df_file_encode_params;

df_file_encode_params df_file_encode_params_default(void);

typedef struct df_rescan_spec
{
	bool wanted;
	bool load_thumbnail;
	bool want_image;
	bool want_handle;
	df_file_type_ref file_type;
	char xmp_sidecar[DF_NAME_CAP];
	ld_size max_thumb_size;
	lf_scan_intent intent;
} df_rescan_spec;

typedef enum df_file_op_status
{
	DF_FILE_OP_OK = 0,
	DF_FILE_OP_FAILED,
	DF_FILE_OP_CANCELLED
} df_file_op_status;

typedef struct df_file_op_result
{
	df_file_op_status code;
	char error_message[DF_MESSAGE_CAP];
	int64_t modified;
	sys_file coherent_handle;
} df_file_op_result;

static inline bool df_file_op_result_success(const df_file_op_result* r)
{
	return r->code == DF_FILE_OP_OK;
}

static inline bool df_file_op_result_failed(const df_file_op_result* r)
{
	return r->code != DF_FILE_OP_OK;
}

typedef struct df_file_update_result
{
	df_file_op_result op;
	bool staged;
	bool scanned;
	bool coherent;
	bool live_file_maybe_changed;
	df_file_scan_result scan;
	df_file_load_result loaded;
	sys_file display_handle;
	int32_t repair_skipped;
	double repair_ended_at;
	bool repair_needs_backup;
} df_file_update_result;

void df_file_update_result_init(df_file_update_result* r);
void df_file_update_result_free(df_file_update_result* r);

bool df_file_crc32_checked(dd_string path, const df_cancel* cancel, uint32_t cancel_gen, uint32_t* out_crc);
/* The checksum the index keeps as crc32c, which is a different polynomial from the one above. */
bool df_file_crc32c_checked(dd_string path, const df_cancel* cancel, uint32_t cancel_gen, uint32_t* out_crc);

typedef struct df_edit_source_revision
{
	sys_file_info attributes;
	uint32_t crc;
} df_edit_source_revision;

typedef struct df_file_update_publish
{
	bool fail_if_exists;
	bool require_unchanged_destination;
	sys_file_info destination_attributes;
	const df_edit_source_revision* source;
	const df_cancel* cancel;
	uint32_t cancel_gen;
} df_file_update_publish;

/* ---- Structure row helpers ----------------------------------------------------------------------------------- */

void df_add_structure_row(df_metadata_kv_list* kv, dd_string key, dd_string value, dd_string shape, dd_string detail);
void df_add_structure_bytes(df_metadata_kv_list* kv, dd_string key, dd_string value, dd_string shape,
                            dd_view_u8 payload);
void df_add_structure_section(df_metadata_kv_list* kv, dd_string key, dd_string id, bool open_by_default);
void df_finish_structure_sections(df_metadata_kv_list* kv);

/* ---- Media name & sidecar helpers ---------------------------------------------------------------------------- */

df_media_name_props df_scan_info_from_title(dd_string name);
bool df_is_subtitle_extension(dd_string ext);
bool df_is_subtitle_suffix(dd_string word);

/* Writes moved sidecar path into out and returns a view of out. */
dd_string df_moved_sidecar_path(dd_string primary, dd_string destination, dd_string sidecar, dd_slice_u8 out);

df_media_name_props df_scan_info_from_path(dd_string name, dd_string folder, dd_string parent_folder);
void df_derive_name_values(df_item_metadata* md, dd_string name, dd_string folder, dd_string parent_folder,
                           df_library_kind library);

/* ---- Load diagnostic & decoders ------------------------------------------------------------------------------ */

typedef struct df_load_diagnostic
{
	ld_size source_dimensions;
	bool over_budget;
	bool truncated;
} df_load_diagnostic;

bool df_reject_over_budget_source(df_load_diagnostic* diagnostic, ld_size source_dimensions, dd_string format,
                                  int32_t bytes_per_pixel);

df_image* df_load_psd(dd_view_u8 data, df_load_diagnostic* diagnostic, bool map_to_srgb);
df_file_load_result df_load_raw(dd_string path, bool can_load_preview, bool wide);
df_image* df_load_png(dd_view_u8 data, bool wide, df_picture_signal* edit, bool map_to_srgb);
df_image* df_load_webp(dd_view_u8 data, bool can_use_yuv, ld_size target_extent, bool map_to_srgb);
df_image* df_load_heif(dd_view_u8 data, df_load_diagnostic* diagnostic, df_picture_signal* edit, bool map_to_srgb);
const char* df_heif_hevc_decoder_id(void);
const char* df_heif_primary_decoder_id(const dd_file_reader* reader);
bool df_load_heif_gain_map(dd_view_u8 data, bool probe, df_gain_map_surface* out);
df_image* df_load_jxl(dd_view_u8 data, df_load_diagnostic* diagnostic, df_picture_signal* edit);

df_image* df_sdr_rendition(const df_image* signal, const lf_hdr_description* hdr, bool wide);
const df_image* df_profile_rendition(const df_image* pixels, dd_view_u8 profile, bool wide);
bool df_libfiles_view(const df_image* s, dd_image_view* out);
dd_image_view df_libfiles_view_as(const df_image* s, dd_pixel_format format);
bool df_load_jpeg_gain_map(dd_view_u8 jpeg, df_gain_map_surface* out);

df_encoded_image* df_save_png(const df_image* surface_in, const lf_embedded_metadata* metadata,
                              const lf_hdr_description* hdr, dd_error* error);
df_encoded_image* df_save_webp(const df_image* surface_in, const lf_embedded_metadata* metadata,
                               const df_file_encode_params* params, dd_error* error);
df_encoded_image* df_save_jpeg(const df_image* surface_in, const lf_embedded_metadata* metadata,
                               const df_file_encode_params* params, lf_jpeg_encoder* encoder, dd_error* error);
df_encoded_image* df_save_jxl(const df_image* surface_in, const lf_embedded_metadata* metadata,
                              const df_file_encode_params* params, dd_orientation orientation_override,
                              dd_error* error);
df_encoded_image* df_save_avif(const df_image* surface_in, const lf_embedded_metadata* metadata,
                               const df_file_encode_params* params, dd_orientation orientation_override,
                               dd_error* error);
df_encoded_image* df_save_surface(df_image_format format, const df_image* surface, const lf_embedded_metadata* metadata,
                                  const df_file_encode_params* params, dd_error* error);
df_image_format df_extension_to_format(dd_string ext);

extern const uint8_t DF_XMP_SIGNATURE[29];
extern const uint8_t DF_ICC_SIGNATURE[12];
extern const uint8_t DF_EXIF_SIGNATURE[6];

bool df_is_exif_signature(dd_view_u8 block);

dd_status df_turn_jpeg_losslessly(lf_jpeg_transformer* transformer, lf_jpeg_encoder* encoder, dd_view_u8 src,
                                  draw_simple_transform transform, df_array* out_bytes, bool* over_budget,
                                  dd_error* error);

/* ---- Pack128, codec_info, image_edits, metadata_edits -------------------------------------------------------- */

typedef struct df_pack128
{
	uint32_t u1;
	uint32_t u2;
	uint32_t u3;
	uint32_t u4;
} df_pack128;

typedef struct df_codec_info
{
	bool item_only;
	char title[DF_LINE_CAP];
	char key[DF_SHORT_TEXT_CAP];
	char extension_default[DF_SHORT_TEXT_CAP];
} df_codec_info;

static const double DF_PHOTO_EDIT_DEFAULT_BRIGHTNESS = 0.0;
static const double DF_PHOTO_EDIT_DEFAULT_CONTRAST = 0.0;
static const double DF_PHOTO_EDIT_DEFAULT_DARKS = 0.0;
static const double DF_PHOTO_EDIT_DEFAULT_VIBRANCE = 0.0;
static const double DF_PHOTO_EDIT_DEFAULT_LIGHTS = 0.0;
static const double DF_PHOTO_EDIT_DEFAULT_MIDTONES = 0.0;
static const double DF_PHOTO_EDIT_DEFAULT_ROTATION = 0.0;
static const double DF_PHOTO_EDIT_DEFAULT_SATURATION = 0.0;
static const double DF_PHOTO_EDIT_DEFAULT_STRAIGHTEN = 0.0;
static const double DF_PHOTO_EDIT_DEFAULT_PERSPECTIVE_H = 0.0;
static const double DF_PHOTO_EDIT_DEFAULT_PERSPECTIVE_V = 0.0;
static const double DF_PHOTO_EDIT_DEFAULT_TEMPERATURE = 0.0;
static const double DF_PHOTO_EDIT_DEFAULT_TINT = 0.0;

typedef struct df_quadd
{
	df_pointd points[4];
} df_quadd;

df_quadd df_quadd_from_size(ld_size size);
bool df_quadd_is_empty(df_quadd q);
bool df_quadd_eq(df_quadd a, df_quadd b);
double df_quadd_angle(df_quadd q);
bool df_quadd_has_point(df_quadd q, df_pointd p);
df_pointd df_quadd_center_point(df_quadd q);
df_rectd df_quadd_bounding_rect(df_quadd q);
df_quadd df_quadd_rotate(df_quadd q, double angle, df_pointd center);
df_quadd df_quadd_crop(df_quadd q, df_rectd bounds);
df_quadd df_quadd_transform(df_quadd q, draw_simple_transform t);

typedef struct df_image_edits
{
	df_quadd crop;
	ld_size scale;
	double brightness;
	double contrast;
	double darks;
	double vibrance;
	double lights;
	double midtones;
	double saturation;
	double perspective_horizontal;
	double perspective_vertical;
	double temperature;
	double tint;
} df_image_edits;

void df_image_edits_init(df_image_edits* e);
void df_image_edits_clear(df_image_edits* e);
bool df_image_edits_eq(const df_image_edits* a, const df_image_edits* b);

static inline bool df_image_edits_has_scale(const df_image_edits* e)
{
	return e->scale.width != 0 && e->scale.height != 0;
}

static inline bool df_image_edits_has_crop_bounds(const df_image_edits* e)
{
	return !df_quadd_is_empty(e->crop);
}

static inline df_quadd df_image_edits_crop_bounds(const df_image_edits* e, ld_size size)
{
	return df_quadd_is_empty(e->crop) ? df_quadd_from_size(size) : e->crop;
}

df_quadd df_image_edits_perspective_bounds(const df_image_edits* e, ld_size size);
df_quadd df_image_edits_effective_crop_bounds(const df_image_edits* e, ld_size size);

static inline bool df_image_edits_has_perspective(const df_image_edits* e)
{
	return e->perspective_horizontal != DF_PHOTO_EDIT_DEFAULT_PERSPECTIVE_H ||
	       e->perspective_vertical != DF_PHOTO_EDIT_DEFAULT_PERSPECTIVE_V;
}

static inline bool df_image_edits_has_color_changes(const df_image_edits* e)
{
	return e->brightness != DF_PHOTO_EDIT_DEFAULT_BRIGHTNESS || e->contrast != DF_PHOTO_EDIT_DEFAULT_CONTRAST ||
	       e->saturation != DF_PHOTO_EDIT_DEFAULT_SATURATION || e->vibrance != DF_PHOTO_EDIT_DEFAULT_VIBRANCE ||
	       e->darks != DF_PHOTO_EDIT_DEFAULT_DARKS || e->midtones != DF_PHOTO_EDIT_DEFAULT_MIDTONES ||
	       e->lights != DF_PHOTO_EDIT_DEFAULT_LIGHTS || e->temperature != DF_PHOTO_EDIT_DEFAULT_TEMPERATURE ||
	       e->tint != DF_PHOTO_EDIT_DEFAULT_TINT;
}

static inline double df_image_edits_rotation_angle(const df_image_edits* e)
{
	return df_quadd_angle(e->crop);
}

static inline bool df_image_edits_has_rotation(const df_image_edits* e)
{
	return df_image_edits_rotation_angle(e) != 0.0;
}

bool df_image_edits_has_crop(const df_image_edits* e, ld_size image_extent);
bool df_image_edits_has_changes(const df_image_edits* e, ld_size image_extent);
bool df_image_edits_is_empty(const df_image_edits* e);
bool df_image_edits_is_no_loss(const df_image_edits* e, ld_size image_extent);

const df_image* df_apply_image_edits(const df_image* source, const df_image_edits* photo_edits, const df_cancel* cancel,
                                     uint32_t cancel_gen, const lf_hdr_description* hdr, dd_view_u8 profile);

bool df_edited_gain_map(const df_gain_map_surface* gain_map, const df_image_edits* edits, ld_size photo_extent,
                        df_gain_map_surface* out);

typedef enum df_face_name_edit_kind
{
	DF_FACE_EDIT_NAME = 0,
	DF_FACE_EDIT_REMOVE,
	DF_FACE_EDIT_RENAME
} df_face_name_edit_kind;

typedef struct df_face_name_edit
{
	df_face_name_edit_kind what;
	bool has_area;
	df_rectd area;
	char name[DF_NAME_CAP];
	char to[DF_NAME_CAP];
} df_face_name_edit;

typedef struct df_face_name_edits
{
	df_array edits; /* df_face_name_edit */
	ld_size stored;
	dd_orientation orientation;
} df_face_name_edits;

void df_face_name_edits_init(df_face_name_edits* f);
void df_face_name_edits_free(df_face_name_edits* f);
dd_status df_face_name_edits_copy(df_face_name_edits* dst, const df_face_name_edits* src);

typedef struct df_metadata_edits
{
	bool has_title;
	char title[DF_LINE_CAP];
	bool has_copyright_notice;
	char copyright_notice[DF_LINE_CAP];
	bool has_copyright_creator;
	char copyright_creator[DF_LINE_CAP];
	bool has_copyright_source;
	char copyright_source[DF_LINE_CAP];
	bool has_copyright_credit;
	char copyright_credit[DF_LINE_CAP];
	bool has_copyright_url;
	char copyright_url[DF_LINE_CAP];
	bool has_description;
	char description[DF_MESSAGE_CAP];
	bool has_comment;
	char comment[DF_MESSAGE_CAP];
	bool has_synopsis;
	char synopsis[DF_MESSAGE_CAP];
	bool has_artist;
	char artist[DF_LINE_CAP];
	bool has_album;
	char album[DF_LINE_CAP];
	bool has_album_artist;
	char album_artist[DF_LINE_CAP];
	bool has_genre;
	char genre[DF_LINE_CAP];
	bool has_show;
	char show[DF_LINE_CAP];

	bool has_date_original;
	int64_t date_original;
	bool has_date_created;
	int64_t date_created;

	bool has_season;
	int32_t season;
	bool has_episode;
	df_xy16 episode;
	bool has_year;
	int32_t year;
	bool has_rating;
	int32_t rating;
	bool has_label;
	char label[DF_SHORT_TEXT_CAP];
	bool has_orientation;
	dd_orientation orientation;

	bool has_track_num;
	df_xy16 track_num;
	bool has_disk_num;
	df_xy16 disk_num;

	df_tag_set add_tags;
	df_tag_set remove_tags;

	bool remove_rating;

	bool has_location_coordinate;
	df_gps location_coordinate;
	bool remove_location_coordinate;
	bool has_location_place;
	char location_place[DF_LINE_CAP];
	bool has_location_state;
	char location_state[DF_LINE_CAP];
	bool has_location_country;
	char location_country[DF_LINE_CAP];

	bool has_faces;
	df_face_name_edits faces;
} df_metadata_edits;

void df_metadata_edits_init(df_metadata_edits* m);
void df_metadata_edits_free(df_metadata_edits* m);
dd_status df_metadata_edits_copy(df_metadata_edits* dst, const df_metadata_edits* src);
bool df_metadata_edits_has_changes(const df_metadata_edits* m);

static inline bool df_metadata_edits_changes_presentation(const df_metadata_edits* m)
{
	return m->has_orientation;
}

typedef struct df_archive_item
{
	uint64_t key;
	uint8_t ui_state;
	bool compressed_size_known;
	int64_t modified_seconds;
	char filename[DF_PATH_CAP];
	char compressed_text[32]; /* Blank when the format has no reliable per-entry size. */
	dd_string full_name;
	uint64_t uncompressed_size;
	uint64_t compressed_size;
	int64_t modified;
} df_archive_item;

/* ---- Still format table & scan/decode helpers ---------------------------------------------------------------- */

typedef struct df_still_decode_request
{
	ld_size target_extent;
	bool can_use_yuv;
	df_decode_intent intent;
	bool fit_within_target;
} df_still_decode_request;

typedef struct df_still_format
{
	lf_image_format format;
	dd_string extensions;
	dd_string description;
	df_file_traits traits;
	df_image_format encoded;
	df_file_scan_result (*scan)(const dd_file_reader* reader, lf_scan_intent intent, bool want_thumbnail,
	                            struct df_files* decoder);
	df_image* (*load)(dd_view_u8 data, df_load_diagnostic* diagnostic, df_picture_signal* edit);
	df_image* (*decode)(struct df_files* ff, dd_view_u8 data, const df_still_decode_request* request);
} df_still_format;

typedef struct df_still_format_view
{
	const df_still_format* p;
	size_t len;
} df_still_format_view;

df_still_format_view df_still_formats(void);
const df_still_format* df_find_still_format(lf_image_format format);
df_file_type df_still_file_type(lf_image_format format);
df_image* df_decode_still_jpeg(struct df_files* ff, dd_view_u8 data, const df_still_decode_request* request);

static inline bool df_is_image_format(lf_image_format format)
{
	const df_still_format* still = df_find_still_format(format);
	return still != NULL && still->encoded != DF_IMAGE_FORMAT_UNKNOWN;
}

df_encoded_image* df_load_image_file(dd_view_u8 data);
const df_image* df_load_image_file_bytes(dd_view_u8 data);
df_file_scan_result df_scan_photo(const dd_file_reader* reader, lf_scan_intent intent, bool want_thumbnail,
                                  struct df_files* decoder);
df_file_scan_result df_scan_photo_libfiles(const dd_file_reader* reader, lf_scan_intent intent, bool want_thumbnail,
                                           struct df_files* decoder);
void df_to_metadata_kv(const dd_block* block, lf_structure_row_list rows, df_metadata_kv_list* out);

typedef struct df_still_scan_extras
{
	lf_brotli_decompressor brotli;
	/* Returns the unpublished thumbnail and reports its own transform on success. */
	df_image* (*container_thumbnail)(void* ctx, const dd_file_reader* reader, bool* orientation_applied);
	void* container_ctx;
} df_still_scan_extras;

df_file_scan_result df_scan_still_libfiles(const dd_file_reader* reader, lf_scan_intent intent, bool want_thumbnail,
                                           struct df_files* decoder, const df_still_scan_extras* extras);
df_file_scan_result df_scan_heif_libfiles(const dd_file_reader* reader, lf_scan_intent intent, bool want_thumbnail,
                                          struct df_files* decoder);
df_file_scan_result df_scan_jxl_libfiles(const dd_file_reader* reader, lf_scan_intent intent, bool want_thumbnail,
                                         struct df_files* decoder);

/* ---- Media scan helpers -------------------------------------------------------------------------------------- */

typedef struct df_media_scan_read
{
	const lf_media_scan_result* scan;
	const dd_allocator* scan_alloc;
	bool scan_allocated;
	df_array cover_art; /* uint8_t */
} df_media_scan_read;

void df_media_scan_read_init(df_media_scan_read* r);
void df_media_scan_read_free(df_media_scan_read* r);

enum
{
	DF_ID3_FRONT_COVER = 3
};

bool df_is_cover_art_picture_type(int32_t id3_type);
df_media_scan_read df_scan_media_file(const sys_file* f, lf_scan_intent intent, bool want_cover_art);
const lf_media_scan_result* df_scan_media_reader(dd_file_reader reader, lf_scan_intent intent, bool inspect_structure);
void df_apply_media_scan(df_file_scan_result* result, df_media_scan_read* read, bool stream_facts);
df_audio_sample_t df_coded_sample_type(uint32_t bits_per_sample, bool float_samples);
void df_add_media_blocks(const lf_media_scan_result* scan, struct df_av_media_info* info, bool with_xmp);
void df_describe_media_streams(const lf_media_scan_result* scan, struct df_av_media_info* info);
void df_overlay_media_scan(const lf_media_scan_result* scan, struct df_av_media_info* info, dd_view_u64 stream_ids);
bool df_language_matches_ui(dd_string iso639, dd_string ui_language);

/* ---- The df_files instance ----------------------------------------------------------------------------------- */

typedef struct df_files
{
	lf_jpeg_transformer* jpeg_transformer;
	lf_jpeg_encoder* jpeg_encoder;
	lf_decoder* decoder;
	struct df_av_scaler* scaler;
} df_files;

dd_status df_files_init(df_files* self);
void df_files_free(df_files* self);

/* metadata and params may be NULL: none, and df_file_encode_params_default's. */
const df_encoded_image* df_files_surface_to_image(df_files* self, const df_image* surface_in,
                                                  const lf_embedded_metadata* metadata,
                                                  const df_file_encode_params* params, df_image_format format,
                                                  dd_error* error);
const df_encoded_image* df_files_surface_to_thumbnail(df_files* self, const df_image* surface_in);
df_image* df_files_image_to_surface(df_files* self, const df_encoded_image* image, ld_size scale_hint, bool can_use_yuv,
                                    const df_cancel* cancel, uint32_t cancel_gen, df_decode_intent intent);
df_image* df_files_bytes_to_surface(df_files* self, dd_view_u8 data, ld_size scale_hint, bool can_use_yuv,
                                    df_decode_intent intent);
df_image* df_files_decode_still(df_files* self, dd_view_u8 data, const df_still_decode_request* request);

const df_image* df_files_fit_within(df_files* self, const df_image* surface_in, ld_size ceiling);

uint64_t df_files_calc_perceptual_hash(df_files* self, dd_view_u8 encoded);
uint64_t df_files_calc_perceptual_hash_surface(const df_image* surface);
df_phash_rotations df_files_calc_perceptual_hash_rotations(df_files* self, dd_view_u8 encoded);
df_phash_rotations df_files_calc_perceptual_hash_rotations_surface(const df_image* surface);

int64_t df_files_estimate_decode_bytes_image(const df_encoded_image* image, ld_size scale_hint);
int64_t df_files_estimate_decode_bytes(ld_size source_dimensions, int32_t bytes_per_pixel);
bool df_files_exceeds_decode_budget_image(const df_encoded_image* image, ld_size scale_hint);
bool df_files_exceeds_decode_budget(ld_size source_dimensions, int32_t bytes_per_pixel);
int64_t df_render_max_decode_bytes(void);
void df_render_set_max_decode_bytes(int64_t bytes);
draw_pixel_difference df_files_pixel_difference(df_files* self, const df_encoded_image* expected,
                                                const df_encoded_image* actual);

bool df_files_save(df_files* self, dd_string path, const df_file_load_result* loaded);

df_file_type_ref df_files_file_type_from_name(dd_string name);

enum
{
	DF_MEDIA_HEADER_PROBE_BYTES = LF_IDENTIFY_BYTES
};

bool df_files_has_media_header_rule(dd_string extension);
bool df_files_media_header_matches(dd_string extension, dd_view_u8 header);

bool df_files_can_save(dd_string path);
bool df_files_can_save_extension(dd_string ext);
pf_file_filters df_files_picture_save_filters(pf_file_filter out[5]);
bool df_files_can_turn(dd_string path);
bool df_files_saves_in_place(dd_string path, const df_image_edits* edits, ld_size dimensions);
bool df_files_turns_in_place(dd_string path, const df_image_edits* edits, ld_size dimensions);
bool df_files_is_jpeg(dd_string name_or_path);
bool df_files_is_raw(dd_string name_or_path);

df_file_scan_result df_files_scan_file(df_files* self, dd_string path, bool load_thumb, df_file_type_ref ft,
                                       dd_string xmp_sidecar, ld_size max_thumb_size, lf_scan_intent intent,
                                       bool want_image);
df_file_scan_result df_files_scan_open_file(df_files* self, const sys_file* f, dd_string path, bool load_thumb,
                                            df_file_type_ref ft, dd_string xmp_sidecar, ld_size max_thumb_size,
                                            lf_scan_intent intent, bool want_image);
df_file_scan_result df_files_scan_reader(df_files* self, const dd_file_reader* reader, dd_string path, bool load_thumb,
                                         df_file_type_ref ft, dd_string xmp_sidecar, ld_size max_thumb_size,
                                         lf_scan_intent intent, bool want_image);

/* Reads a still's bytes for thumbnailing into out (df_array of uint8_t). */
dd_status df_files_read_thumbnail_source(dd_string path, df_file_type_ref ft, df_array* out);
df_file_scan_result df_files_scan_thumbnail_source(df_files* self, dd_view_u8 data, ld_size max_thumb_size);

df_file_load_result df_files_load(df_files* self, dd_string path, bool can_load_preview, df_decode_intent intent);

df_file_update_result df_files_update(df_files* self, dd_string path_src, dd_string path_dst,
                                      const df_metadata_edits* metadata_edits, const df_image_edits* photo_edits,
                                      const df_file_encode_params* params, bool create_original, dd_string src_xmp_name,
                                      dd_string dst_xmp_name, const df_rescan_spec* rescan,
                                      const df_file_update_publish* publish);

df_file_update_result df_files_update_in_place(df_files* self, dd_string path, const df_metadata_edits* metadata_edits,
                                               const df_image_edits* photo_edits, const df_file_encode_params* params,
                                               bool create_original, dd_string xmp_name, const df_rescan_spec* rescan);

df_file_update_result df_files_update_av(df_files* self, dd_string path_src, dd_string path_dst,
                                         const struct df_av_edits* edits, const df_metadata_edits* carried,
                                         bool create_original, dd_string src_xmp_name, dd_string dst_xmp_name,
                                         const df_rescan_spec* rescan, const df_file_update_publish* publish);

/* Appends df_archive_item records to out (initialized df_array of df_archive_item). */
dd_status df_files_list_archive(dd_string zip_file_path, df_array* out);

/* Draws listing into a BGRX8 df_image (refs 1). Caller releases with df_image_release. */
const df_image* df_files_c64_listing_surface(const c64_listing* listing, uint32_t fg, uint32_t bg);
df_file_scan_result df_files_scan_c64_media(dd_view_u8 data);
df_file_scan_result df_files_scan_sid(dd_view_u8 data);

df_file_op_result df_replace_file(dd_string dst, dd_string src, bool create_original);

df_file_op_result df_replacement_flush_result(bool flushed, dd_string error_message);

typedef struct df_file_read_stream
{
	sys_file file;
	uint64_t size;
	uint64_t window_start;
	size_t window_len;
	df_array buffer;
} df_file_read_stream;

void df_file_read_stream_init(df_file_read_stream* s);
bool df_file_read_stream_open(df_file_read_stream* s, dd_string path);
bool df_file_read_stream_read(df_file_read_stream* s, uint64_t offset, uint8_t* out, size_t len);
void df_file_read_stream_close(df_file_read_stream* s);

void df_files_set_before_update_publish_for_test(void (*fn)(dd_string path));

#ifdef __cplusplus
}
#endif

#endif
