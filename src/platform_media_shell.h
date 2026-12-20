// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Diffractor-specific platform integrations: portable devices (MTP/PTP), WIA scanner, CD burning,
// desktop wallpaper, and Windows Shell media properties/tags/thumbnails.

#ifndef DF_PLATFORM_MEDIA_SHELL_H
#define DF_PLATFORM_MEDIA_SHELL_H

#include "df_base.h"
#include "files.h"

#ifdef __cplusplus
extern "C"
{
#endif

enum
{
	DF_MAX_THUMBNAILS_TO_DISPLAY = 5
};

/* Encoded thumbnails held across the whole result set. Fixed rather than scaled to the machine:
   what it buys is scroll-back without a database hop, and one screen of scroll-back is the same
   amount of work everywhere. At the 320x256 thumbnail size this is a few thousand items. */
static const size_t DF_MAX_THUMBNAIL_BYTES = (size_t)32 * 1024 * 1024;

/* ---- Portable devices (MTP/PTP phones and cameras) ----------------------------------------------------------- */

typedef struct df_portable_device
{
	dd_string id;          /* interned */
	dd_string name;        /* interned */
	dd_string unavailable; /* interned */
} df_portable_device;

/* Appends df_portable_device records to out (initialized with stride sizeof(df_portable_device)). Any thread. */
dd_status df_portable_devices(df_array* out);

typedef struct df_portable_file
{
	dd_string id;     /* interned */
	dd_string folder; /* interned */
	dd_string name;   /* interned */
	uint64_t size;
	uint64_t modified;
	uint64_t created;
} df_portable_file;

/* Appends df_portable_file records from device_id under top_folders to out (initialized with stride
   sizeof(df_portable_file)). Stops early if cancel advances past cancel_gen. Any thread. */
dd_status df_portable_device_files(dd_string device_id, dd_view_string top_folders, const df_cancel* cancel,
                                   uint32_t cancel_gen, df_array* out);

typedef struct df_portable_copy
{
	dd_string id;
	dd_string destination;
	uint64_t modified;
	uint64_t created;
} df_portable_copy;

typedef struct df_portable_copy_view
{
	const df_portable_copy* p;
	size_t len;
} df_portable_copy_view;

typedef struct df_portable_unreadable
{
	size_t index;
	char message[DF_LINE_CAP];
} df_portable_unreadable;

typedef struct df_portable_copy_result
{
	df_array copied;     /* dd_string (interned) */
	df_array unreadable; /* df_portable_unreadable */
	df_file_op_result stopped;
} df_portable_copy_result;

void df_portable_copy_result_init(df_portable_copy_result* r);
void df_portable_copy_result_free(df_portable_copy_result* r);

typedef void (*df_portable_progress_fn)(void* ctx, size_t tried);

/* Copies files from device_id, reporting progress via progress(progress_ctx, tried). Populates *out (caller frees
   with df_portable_copy_result_free). Any thread. */
dd_status df_copy_from_portable_device(dd_string device_id, df_portable_copy_view files, const df_cancel* cancel,
                                       uint32_t cancel_gen, df_portable_progress_fn progress, void* progress_ctx,
                                       df_portable_copy_result* out);

/* ---- Desktop wallpaper, optical burning, and WIA scanning ---------------------------------------------------- */

bool df_can_set_desktop_wallpaper(void);
void df_set_desktop_wallpaper(dd_string path);
bool df_has_burner(void);
bool df_burn_to_cd(dd_view_string files, dd_view_string folders);

typedef struct df_scan_result
{
	bool success;
	char saved_file_path[DF_PATH_CAP];
	char error_message[DF_LINE_CAP];
} df_scan_result;

bool df_can_scan(void);
df_scan_result df_scan(dd_string save_path);

/* ---- Shell metadata, tags, and cloud-placeholder thumbnails -------------------------------------------------- */

/* What Explorer shows of a file, as its property store reads it - for a JPEG or TIFF, through Windows' photo handler
   and its policies over EXIF, IPTC and XMP. The rating is the shell's, 1 to 99, and the date taken local time (sys
   100ns units), as Explorer shows them. */
typedef struct df_shell_metadata_result
{
	bool has_title;
	dd_string title; /* interned */
	bool has_comment;
	dd_string comment; /* interned */
	bool has_subject;
	dd_string subject; /* interned */
	df_array authors;  /* dd_string (interned) */
	bool has_copyright;
	dd_string copyright; /* interned */
	df_array tags;       /* dd_string (interned) */
	bool has_rating;
	int32_t rating;
	bool has_date_taken;
	int64_t date_taken; /* sys time, local wall clock */
} df_shell_metadata_result;

void df_shell_metadata_result_init(df_shell_metadata_result* r);
void df_shell_metadata_result_free(df_shell_metadata_result* r);

df_file_op_result df_write_shell_tags(dd_string path, dd_view_string tags);

/* Writes through the same store, as an edit in Explorer's Details does: each value given, an empty text taking its
   property out, and the authors and tags where there are any. */
df_file_op_result df_write_shell_metadata(dd_string path, const df_shell_metadata_result* values);

/* Reads shell metadata for path. Caller must free with df_shell_metadata_result_free. */
df_shell_metadata_result df_read_shell_metadata(dd_string path);

typedef enum df_cached_file_properties_response
{
	DF_SHELL_PROPS_OK = 0,
	DF_SHELL_PROPS_FAIL,
	DF_SHELL_PROPS_PENDING
} df_cached_file_properties_response;

typedef struct df_shell_properties
{
	bool has_album_artist;
	dd_string album_artist; /* interned */
	bool has_artist;
	dd_string artist; /* interned */
	bool has_title;
	dd_string title; /* interned */
	bool has_genre;
	dd_string genre; /* interned */
	bool has_album;
	dd_string album; /* interned */
	bool has_comment;
	dd_string comment; /* interned */
	bool has_year;
	uint32_t year;
	bool has_track;
	uint32_t track;
	bool has_width;
	uint32_t width;
	bool has_height;
	uint32_t height;
	bool has_orientation;
	uint16_t orientation;
	bool has_date_taken;
	uint64_t date_taken; /* sys time, UTC */
	df_array keywords;   /* dd_string (interned) */
	bool has_latitude;
	double latitude;
	bool has_longitude;
	double longitude;
	df_array thumbnail; /* uint8_t */
} df_shell_properties;

void df_shell_properties_init(df_shell_properties* p);
void df_shell_properties_free(df_shell_properties* p);

df_cached_file_properties_response df_read_shell_properties(dd_string path, df_shell_properties* properties_out);

typedef struct df_bgra_pixels
{
	uint32_t width;
	uint32_t height;
	df_array pixels; /* uint8_t */
} df_bgra_pixels;

void df_bgra_pixels_init(df_bgra_pixels* p);
void df_bgra_pixels_free(df_bgra_pixels* p);

df_cached_file_properties_response df_get_shell_thumbnail(dd_string path, ld_size requested_extent, bool allow_network,
                                                          df_bgra_pixels* thumbnail_out);

typedef enum df_mail_result
{
	DF_MAIL_SENT = 0,
	DF_MAIL_CANCELED,
	DF_MAIL_FAILED
} df_mail_result;

typedef struct df_assoc_handler
{
	dd_string name; /* interned */
	int32_t weight;
} df_assoc_handler;

struct df_item_set;
struct ui_window;

bool df_platform_can_print(void);
void df_platform_print(const struct df_item_set* items);
bool df_platform_can_share_files(void);
bool df_share_files(dd_view_string paths, dd_string title);
bool df_platform_can_send_mail(void);
df_mail_result df_send_mail(dd_view_string paths);
bool df_platform_can_eject(void);
bool df_platform_eject(dd_string path);
bool df_platform_can_show_file_properties(void);
void df_show_file_properties(struct ui_window* window, dd_view_string paths);
dd_status df_platform_install(dd_string installer_path, dd_string target_folder, dd_string expected_signer,
                              dd_error* error);
void df_platform_assoc_handlers(dd_string extension, df_array* out);
bool df_platform_invoke_assoc_handler(dd_string extension, dd_string handler_name, dd_view_string paths);
dd_status df_platform_copy_symlink(dd_string src, dd_string dst, bool replace_existing, dd_error* error);

#ifdef __cplusplus
}
#endif

#endif
