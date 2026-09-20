// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Internal declarations shared between files.c and files_update.c. Not part of the public
// interface; only files*.c files include this header.

#ifndef DF_FILES_INTERNAL_H
#define DF_FILES_INTERNAL_H

#include "files.h"
#include "libdesktop/sys/sync.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* ---- Shared helpers defined in files.c, called by files_update.c --------------------------------------------- */

lf_image_format df_still_format_of(dd_view_u8 head);

/* Scans in-memory still bytes into a packed lf_scan_parts block (*out). Caller frees with dd_block_free(&(*out)->block,
   alloc) when *allocated is true. */
dd_status df_scan_memory(dd_view_u8 bytes, const dd_allocator* alloc, const lf_scan_parts** out, bool* allocated,
                         dd_error* error);

/* Maps an ICC profile's colours to sRGB in place on pixels. */
void df_show_profile_as_srgb(dd_view_u8 file, df_image* pixels);

draw_simple_transform df_angle_to_transform(int32_t angle);

/* Converts a dd_image_view to libfiles' lf_image_view? Note: libfiles uses dd_image_view directly! */

/* Test hook invoked before publishing a staged update. */
void df_files_call_before_update_publish(dd_string destination);

/* Test hook: consumes the pending WebP chunk fourcc to refuse, or returns empty. */
dd_string df_files_take_fail_next_webp_chunk(dd_slice_u8 out);

/* ---- Functions implemented in files_update.c, called by files.c -------------------------------------------------- */

df_file_op_result df_files_update_impl(df_files* self, dd_string path_src, dd_string path_dst,
                                       const df_metadata_edits* metadata_edits, const df_image_edits* photo_edits,
                                       const df_file_encode_params* params, bool create_original,
                                       dd_string src_xmp_name, dd_string dst_xmp_name,
                                       const df_file_update_publish* publish, bool* live_file_maybe_changed,
                                       const struct df_av_edits* av, const df_cancel* cancel, uint32_t cancel_gen,
                                       df_file_update_result* av_report);

void df_files_finish_update(df_files* self, df_file_update_result* result, bool live_file_maybe_changed,
                            dd_string path_dst, dd_string dst_xmp_name, const df_rescan_spec* rescan);

/* ---- Internal methods on df_files defined in files.c --------------------------------------------------------- */

struct df_av_scaler* df_files_scaler(df_files* self);

df_image* df_files_decode_jpeg(df_files* self, dd_view_u8 data, ld_size target_extent, bool can_use_yuv,
                               bool has_orientation_override, dd_orientation orientation_override, bool* is_yuv,
                               const df_cancel* cancel, uint32_t cancel_gen, df_decode_intent intent,
                               bool fit_within_target);

df_file_scan_result df_files_scan_still_bytes(df_files* self, dd_view_u8 data, lf_scan_intent intent, bool load_thumb,
                                              bool want_image, ld_size max_thumb_size);

/* Test hook for JPEG decode. */
df_image* df_files_test_decode_jpeg(df_files* ff, dd_view_u8 data, ld_size target_extent, bool can_use_yuv,
                                    df_decode_intent intent, bool* is_yuv);

#ifdef __cplusplus
}
#endif

#endif
