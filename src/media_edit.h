// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: A photo's edits applied to its pixels, a byte a channel or sixteen bits: perspective,
// straightening, crop and scale - resampled with Catmull-Rom, as the edit preview draws - and then the
// colour adjustments, which an HDR picture's signal takes as its SDR rendition is shown taking them, and
// colours an ICC profile describes as their sRGB rendition is.

#ifndef DF_MEDIA_EDIT_H
#define DF_MEDIA_EDIT_H

#include "df_base.h"
#include "files.h"
#include "libfiles/hdr.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* Applies photo_edits to source: perspective, straightening, crop and scale, then colour grading.
   Reads source, photo_edits, cancel (may be null), hdr (may be null), and profile (may be empty).
   Returns a newly retained df_image* that the caller must release with df_image_release: source itself
   (retained) when no edit changes it, or NULL when allocation fails, inputs are invalid, or cancel
   is triggered. Safe to call from any thread. */
const df_image* df_apply_image_edits(const df_image* source, const df_image_edits* photo_edits, const df_cancel* cancel,
                                     uint32_t cancel_gen, const lf_hdr_description* hdr, dd_view_u8 profile);

#ifdef __cplusplus
}
#endif

#endif
