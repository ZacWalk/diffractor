// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The app's own colours beside the UI's palette: the highlights that mark ranked items,
// sidecars and duplicates, and the collection's calendar and globe.

#ifndef DF_APP_COLORS_H
#define DF_APP_COLORS_H

#include "libdesktop/draw/color.h"

#include <stdint.h>

/* Packed 0xAABBGGRR colours (blue-green-red in the low 24 bits, opaque alpha 0xFF). */
static const uint32_t DF_COLOR_RANK_BACKGROUND = UINT32_C(0xFF997711);
static const uint32_t DF_COLOR_SIDECAR_BACKGROUND = UINT32_C(0xFF6677CC);
static const uint32_t DF_COLOR_DUPLICATE_BACKGROUND = UINT32_C(0xFF7711AA);
static const uint32_t DF_COLOR_COLLECTION_ORANGE = UINT32_C(0xFF1166CC);

static inline draw_color df_color_rank_background(void)
{
	return draw_color_from_color32(DF_COLOR_RANK_BACKGROUND);
}

static inline draw_color df_color_sidecar_background(void)
{
	return draw_color_from_color32(DF_COLOR_SIDECAR_BACKGROUND);
}

static inline draw_color df_color_duplicate_background(void)
{
	return draw_color_from_color32(DF_COLOR_DUPLICATE_BACKGROUND);
}

#endif
