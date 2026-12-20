// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Globe UI tile-source adapter connecting df_globe_renderer to df_map_tile_cache.

#include "ui_globe.h"

static int32_t globe_source_max_level(void* ctx)
{
	const df_globe_tile_cache_source* self = (const df_globe_tile_cache_source*)ctx;
	return self->max_level;
}

static const df_image* globe_source_tile(void* ctx, int32_t z, int32_t x, int32_t y)
{
	const df_globe_tile_cache_source* self = (const df_globe_tile_cache_source*)ctx;
	if (self->cache == NULL)
	{
		return NULL;
	}
	return df_map_tile_cache_surface(self->cache, df_map_tile_id_make(x, y, z));
}

static void globe_source_want(void* ctx, int32_t z, int32_t x, int32_t y)
{
	df_globe_tile_cache_source* self = (df_globe_tile_cache_source*)ctx;
	df_map_tile_id* id = (df_map_tile_id*)df_array_push(&self->wanted);
	if (id != NULL)
	{
		*id = df_map_tile_id_make(x, y, z);
	}
}

void df_globe_tile_cache_source_init(df_globe_tile_cache_source* self, df_map_tile_cache* cache, int32_t max_level)
{
	memset(self, 0, sizeof *self);
	self->cache = cache;
	self->max_level = df_clamp_i32(max_level, -1, DF_MAP_MAX_ZOOM);
	df_array_init(&self->wanted, sizeof(df_map_tile_id));
}

void df_globe_tile_cache_source_free(df_globe_tile_cache_source* self)
{
	df_array_free(&self->wanted);
}

df_globe_tile_source df_globe_tile_cache_source_interface(df_globe_tile_cache_source* self)
{
	df_globe_tile_source src;
	src.ctx = self;
	src.max_level = globe_source_max_level;
	src.tile = globe_source_tile;
	src.want = globe_source_want;
	return src;
}

void df_globe_tile_cache_source_flush_wants(df_globe_tile_cache_source* self, df_gps centre)
{
	if (self->cache != NULL && self->wanted.count > 0)
	{
		df_order_tiles_from((df_map_tile_id_slice){(df_map_tile_id*)self->wanted.p, self->wanted.count}, centre);
		df_map_tile_cache_show(self->cache,
		                       (df_map_tile_id_view){(const df_map_tile_id*)self->wanted.p, self->wanted.count});
	}
	df_array_clear(&self->wanted);
}
