// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Common map tile types, coordinate math, the tile cache, and the flat map's rendering
// engine. The tile cache fetches tiles through the SQLite tile store, following the OSM tile usage
// policy, for the Locate map (df_map_view) and the Explore globe; the engine handles the flat map's
// panning, zooming, marker clustering, picked-marker highlight, and crosshair rendering.

#ifndef DF_UI_MAP_COMMON_H
#define DF_UI_MAP_COMMON_H

#include "df_base.h"
#include "libdesktop/draw/textures.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/ui/event.h"
#include "model_location.h"
#include "model_tile_cache.h"
#include "util_kdtree.h"

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

static const double DF_MAP_PI = 3.14159265358979323846;

enum
{
	/* Standard slippy-map tile dimension in pixels (OpenStreetMap tiles are 256x256). */
	DF_TILE_SIZE = 256,
	/* Tile levels the shared tile source serves. */
	DF_MAP_MIN_ZOOM = 3,
	DF_MAP_MAX_ZOOM = 18,
	DF_MAP_DEFAULT_ZOOM = 16,
	/* World-pixel size of the cell markers are aggregated into. */
	DF_MAP_CLUSTER_CELL_PX = 44,
	/* Maximum downloads in flight at once. */
	DF_MAP_TILE_MAX_DOWNLOADS = DF_MAP_TILE_DOWNLOADS,
	/* Default in-memory decoded tile capacity. */
	DF_MAP_TILE_DEFAULT_CAPACITY = 1000,
	/* Retry delay after a failed tile fetch, in milliseconds. */
	DF_MAP_TILE_RETRY_AFTER_MS = 10000
};

/* Canonical OpenStreetMap tile host required by the OSM tile usage policy. */
static const dd_string DF_OSM_TILE_HOST = DD_STR("tile.openstreetmap.org");

/* Slippy-map tile coordinate. */
typedef struct df_map_tile_id
{
	int32_t x;
	int32_t y;
	int32_t z;
} df_map_tile_id;

typedef struct df_map_tile_id_view
{
	const df_map_tile_id* p;
	size_t len;
} df_map_tile_id_view;

typedef struct df_map_tile_id_slice
{
	df_map_tile_id* p;
	size_t len;
} df_map_tile_id_slice;

static inline df_map_tile_id df_map_tile_id_make(int32_t x, int32_t y, int32_t z)
{
	df_map_tile_id id;
	id.x = x;
	id.y = y;
	id.z = z;
	return id;
}

static inline bool df_map_tile_id_eq(df_map_tile_id a, df_map_tile_id b)
{
	return a.x == b.x && a.y == b.y && a.z == b.z;
}

static inline int32_t df_map_tile_id_cmp(df_map_tile_id a, df_map_tile_id b)
{
	if (a.z != b.z)
	{
		return a.z < b.z ? -1 : 1;
	}
	if (a.x != b.x)
	{
		return a.x < b.x ? -1 : 1;
	}
	if (a.y != b.y)
	{
		return a.y < b.y ? -1 : 1;
	}
	return 0;
}

/* Non-zero 64-bit hash for df_hash. Pure, any thread. */
static inline uint64_t df_map_tile_id_hash(df_map_tile_id id)
{
	return df_hash_bytes((dd_view_u8){(const uint8_t*)&id, sizeof id});
}

/* Tile coordinate paired with its screen drawing position (in dips). */
typedef struct df_map_tile
{
	df_map_tile_id coord;
	ld_point screen_pos;
} df_map_tile;

typedef struct df_map_tile_view
{
	const df_map_tile* p;
	size_t len;
} df_map_tile_view;

/* Converts longitude to a tile's X coordinate at zoom level. Pure, any thread. */
static inline double df_lon_to_tile_x(double lon, int32_t zoom)
{
	return (lon + 180.0) / 360.0 * ldexp(1.0, zoom);
}

/* Converts latitude to a tile's Y coordinate at zoom level. Pure, any thread. */
static inline double df_lat_to_tile_y(double lat, int32_t zoom)
{
	const double max_mercator_latitude = 85.05112878;
	const double clamped = df_clamp_f64(lat, -max_mercator_latitude, max_mercator_latitude);
	const double lat_rad = clamped * DF_MAP_PI / 180.0;
	return (1.0 - asinh(tan(lat_rad)) / DF_MAP_PI) / 2.0 * ldexp(1.0, zoom);
}

/* World-space marker cell for coordinate at zoom with cell_size. Pure, any thread. */
static inline ld_point df_map_marker_world_cell(df_gps coordinate, int32_t zoom, int32_t cell_size)
{
	ld_point pt;
	pt.x = (int32_t)floor(df_lon_to_tile_x(coordinate.longitude, zoom) * (double)DF_TILE_SIZE / (double)cell_size);
	pt.y = (int32_t)floor(df_lat_to_tile_y(coordinate.latitude, zoom) * (double)DF_TILE_SIZE / (double)cell_size);
	return pt;
}

/* Sorts tiles in place nearest to centre first (shorter way round across the date line).
   Reads and writes tiles. Any thread. */
void df_order_tiles_from(df_map_tile_id_slice tiles, df_gps centre);

/* Computes the visible tiles for bounds (dips), scroll_offset (dips), center and zoom, appending
   df_map_tile records to out_tiles (initialized df_array of sizeof(df_map_tile)). Any thread. */
dd_status df_get_tiles_for_view(ld_rect bounds, ld_point scroll_offset, df_gps center, int32_t zoom,
                                df_array* out_tiles);

/* Formats "/z/x/y.png" into out and returns a view of it. Any thread. */
dd_string df_generate_tile_path(df_map_tile_id coord, dd_slice_u8 out);

/* Formats "Diffractor/<version> (+https://diffractor.com)" into out and returns a view of it. Any thread. */
dd_string df_tile_user_agent(dd_slice_u8 out);

/* Draws "© OpenStreetMap contributors" in the bottom-right corner of bounds (dips) into p->rec.
   UI thread (inside UI_EV_PAINT). */
void df_draw_map_attribution(const ui_paint_event* p, ld_rect bounds);

/* ---- Map tile cache ------------------------------------------------------------------------------------------ */

/* Custom downloader callback (primarily for tests). Must return a retained df_bytes* (refs 1) or NULL. */
typedef const df_bytes* df_map_tile_download_fn(void* ctx, df_map_tile_id coord);

/* UI-thread invalidation callback invoked when a newly decoded tile is published while the cache lives. */
typedef void df_map_tile_invalidate_fn(void* ctx);

typedef struct df_map_tile_entry df_map_tile_entry;
typedef struct df_map_tile_liveness df_map_tile_liveness;
typedef struct df_map_tile_download_queue df_map_tile_download_queue;

/* Decoded map tiles, keyed by address and fetched as a view shows them: from the SQLite tile store
   when it holds them, otherwise from OpenStreetMap, which the store then keeps. */
typedef struct df_map_tile_cache
{
	size_t capacity;
	df_array entries; /* df_map_tile_cache_slot { df_map_tile_id coord; const df_map_tile_entry* entry; } */
	df_hash index;    /* df_map_tile_id_hash -> index in entries */
	const df_map_tile_liveness* liveness;
	const df_map_tile_download_queue* downloads;
} df_map_tile_cache;

/* Initializes self with an invalidation callback and max decoded tile capacity (0 uses default 1000).
   UI thread. */
void df_map_tile_cache_init(df_map_tile_cache* self, df_map_tile_invalidate_fn* invalidate, void* ctx, size_t capacity);

/* Releases all entries, marks liveness dead, and frees owned arrays. UI thread. */
void df_map_tile_cache_free(df_map_tile_cache* self);

/* Overrides the network downloader (for tests). Thread-safe. */
void df_map_tile_cache_download_with(df_map_tile_cache* self, df_map_tile_download_fn* fn, void* ctx);

/* Sets the tiles currently visible, ordered most wanted first. Triggers DB/network fetches for
   missing tiles not already in flight or in retry cooldown, and evicts out-of-view entries past capacity.
   UI thread. */
void df_map_tile_cache_show(df_map_tile_cache* self, df_map_tile_id_view tiles);

/* Returns a retained df_image* for coord if decoded, or NULL. Caller releases with df_image_release.
   Thread-safe while the UI thread keeps the entry table stable. */
const df_image* df_map_tile_cache_surface(const df_map_tile_cache* self, df_map_tile_id coord);

/* Marks all entries out of view and clears the entry table. UI thread. */
void df_map_tile_cache_clear(df_map_tile_cache* self);

/* Destroys the tile server's host, which the first network fetch makes and every fetch then shares. Once the workers
   that fetch have stopped. */
void df_map_osm_host_shutdown(void);

/* ---- Flat map engine ----------------------------------------------------------------------------------------- */

typedef struct df_map_cluster
{
	ld_point screen_pos; /* in dips */
	int32_t count;
	uint32_t rep_index;
} df_map_cluster;

typedef struct df_map_marker
{
	df_gps coordinate;
	uint32_t count;
} df_map_marker;

typedef struct df_map_marker_view
{
	const df_map_marker* p;
	size_t len;
} df_map_marker_view;

typedef struct df_map_marker_cell
{
	df_gps coordinate;
	int32_t count;
	uint32_t rep_index;
} df_map_marker_cell;

/* Immutable spatial snapshot of aggregated markers built off the UI thread. */
typedef struct df_map_marker_snapshot
{
	df_shared shared; /* kind DF_SHARED_MAP_MARKER_SNAPSHOT */
	int32_t zoom;
	df_array cells; /* df_map_marker_cell */
	df_kd_points coords;
	df_kd_tree tree;
	bool has_markers;
} df_map_marker_snapshot;

/* Builds a marker snapshot for markers at zoom. Returns retained snapshot (refs 1) or NULL on OOM.
   Caller releases with df_map_marker_snapshot_release. Any thread. */
const df_map_marker_snapshot* df_map_engine_prepare_marker_snapshot(df_map_marker_view markers, int32_t zoom);

const df_map_marker_snapshot* df_map_marker_snapshot_retain(const df_map_marker_snapshot* s);
void df_map_marker_snapshot_release(const df_map_marker_snapshot* s);

static inline size_t df_map_engine_prepared_marker_count(const df_map_marker_snapshot* markers)
{
	return markers != NULL ? markers->cells.count : 0;
}

typedef struct df_map_texture_entry
{
	df_map_tile_id coord;
	draw_texture_ref tex;
} df_map_texture_entry;

typedef struct df_map_engine
{
	df_map_tile_invalidate_fn* invalidate;
	void* invalidate_ctx;

	int32_t zoom;
	df_gps location;
	ld_point scroll_offset;
	ld_point temp_drag_offset;

	df_map_tile_cache tiles;
	df_array texture_cache; /* df_map_texture_entry */
	df_hash texture_index;  /* df_map_tile_id_hash -> index in texture_cache */

	const df_map_marker_snapshot* markers; /* retained */
	df_array clusters;                     /* df_map_cluster */
	bool clusters_dirty;
	ld_size cluster_extent;
	size_t last_cluster_work;
	bool crosshair;
} df_map_engine;

/* Initializes self. invalidate is called on the UI thread when tiles arrive. UI thread. */
void df_map_engine_init(df_map_engine* self, df_map_tile_invalidate_fn* invalidate, void* ctx);

/* Frees all resources held by self, removing any GPU textures from textures (may be NULL). UI thread. */
void df_map_engine_free(df_map_engine* self, draw_textures* textures);

static inline df_gps df_map_engine_location(const df_map_engine* self)
{
	return self->location;
}

static inline int32_t df_map_engine_zoom_level(const df_map_engine* self)
{
	return self->zoom;
}

static inline size_t df_map_engine_last_cluster_work(const df_map_engine* self)
{
	return self->last_cluster_work;
}

void df_map_engine_show_crosshair(df_map_engine* self, bool show);
void df_map_engine_set_location(df_map_engine* self, df_gps loc, ld_rect bounds, draw_textures* textures);
df_gps df_map_engine_calc_center_gps(const df_map_engine* self);

/* Renders tiles, markers, crosshair (if enabled), and OSM attribution into p->rec.
   textures may be NULL (draws placeholders). extent is in dips. UI thread (inside UI_EV_PAINT). */
void df_map_engine_render(df_map_engine* self, const ui_paint_event* p, draw_textures* textures, ld_size extent);

bool df_map_engine_zoom(df_map_engine* self, int32_t delta, ld_rect bounds, draw_textures* textures);
void df_map_engine_pan_start(df_map_engine* self);
df_gps df_map_engine_pan(df_map_engine* self, ld_point start_loc, ld_point current_loc, ld_rect bounds,
                         draw_textures* textures);
df_gps df_map_engine_pan_end(df_map_engine* self, ld_point start_loc, ld_point final_loc, ld_rect bounds,
                             draw_textures* textures);

void df_map_engine_clear_caches(df_map_engine* self, draw_textures* textures);
void df_map_engine_free_graphics_resources(df_map_engine* self, draw_textures* textures);

/* Publishes a worker-prepared marker snapshot (retains it, releasing any previous one). UI thread. */
void df_map_engine_set_marker_snapshot(df_map_engine* self, const df_map_marker_snapshot* markers);

/* Convenience: prepares and sets markers synchronously. UI thread. */
void df_map_engine_set_markers(df_map_engine* self, df_map_marker_view markers);

/* Appends df_gps coordinates of visible clusters into out_coords (initialized df_array of df_gps). UI thread. */
dd_status df_map_engine_visible_cluster_coordinates(df_map_engine* self, ld_size extent, df_array* out_coords);

/* Returns the GPS coordinate at screen point p (in dips) for extent (in dips). UI thread. */
df_gps df_map_engine_gps_at_screen(const df_map_engine* self, ld_point p, ld_size extent);

/* Returns the representative marker index of the cluster under loc (in dips), or -1 if none.
   anchor_out and count_out may be NULL. UI thread. */
int32_t df_map_engine_hit_test_marker(const df_map_engine* self, ld_point loc, ld_size extent, ld_point* anchor_out,
                                      int32_t* count_out);

/* Triggers tile fetches for bounds (in dips). UI thread. */
void df_map_engine_fetch_tiles_for_bounds(df_map_engine* self, ld_rect bounds, draw_textures* textures);

/* Overrides the shared SQLite tile cache database for tests. Pass NULL to restore default. */
void df_map_tile_cache_set_test_db(df_tile_cache_db* db);

/* Returns the squared Euclidean distance in pixels from point p to rectangle r (0 if inside). */
int64_t df_distance_squared(ld_point p, ld_rect r);

#ifdef __cplusplus
}
#endif

#endif
