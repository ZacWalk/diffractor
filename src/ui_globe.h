// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The globe's UI interface - re-exports the orthographic projection, view framing, and
// software rasteriser from render_globe.h, and provides the tile-source adapter that connects
// df_globe_renderer to df_map_tile_cache for Explore's globe canvas.

#ifndef DF_UI_GLOBE_H
#define DF_UI_GLOBE_H

#include "render_globe.h"
#include "ui_map_common.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* Connects a df_globe_renderer to a df_map_tile_cache: tile() reads decoded tiles from the cache
   from any worker band thread, and want() collects requested tile coordinates on the UI thread so
   df_globe_tile_cache_flush_wants() can pass them to df_map_tile_cache_show() ordered from centre. */
typedef struct df_globe_tile_cache_source
{
	df_map_tile_cache* cache;
	int32_t max_level;
	df_array wanted; /* df_map_tile_id */
} df_globe_tile_cache_source;

/* Initializes self over cache with max_level (clamped to DF_MAP_MAX_ZOOM). UI thread. */
void df_globe_tile_cache_source_init(df_globe_tile_cache_source* self, df_map_tile_cache* cache, int32_t max_level);

/* Frees the wanted array owned by self. UI thread. */
void df_globe_tile_cache_source_free(df_globe_tile_cache_source* self);

/* Returns a df_globe_tile_source vtable pointing at self, valid while self lives. UI thread. */
df_globe_tile_source df_globe_tile_cache_source_interface(df_globe_tile_cache_source* self);

/* Orders collected wanted tiles nearest to centre first, hands them to self->cache, and clears
   self->wanted. UI thread, called immediately after df_globe_renderer_render. */
void df_globe_tile_cache_source_flush_wants(df_globe_tile_cache_source* self, df_gps centre);

#ifdef __cplusplus
}
#endif

#endif
