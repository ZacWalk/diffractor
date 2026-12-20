// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The globe's geometry and software rasteriser - the orthographic projection the sidebar's
// and Explore's globes are drawn and targeted with, how a drag or a zoom moves the view, where a
// collection deserves to be framed, and the software rasteriser that resamples an equirectangular
// world map (and map tiles) onto the sphere.

#ifndef DF_RENDER_GLOBE_H
#define DF_RENDER_GLOBE_H

#include "df_base.h"
#include "model_location.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

static const double DF_GLOBE_PI = 3.14159265358979323846;

/* How far inside the limb a point must sit to count as facing the viewer, as the view-space z of
   its unit vector. Anything closer to the edge is a sliver the user cannot aim at. */
static const double DF_GLOBE_MIN_VISIBLE_Z = 0.10;

/* Degrees the view turns per pixel of drag, at radius R: a drag across the full diameter turns
   the globe half way round. */
static const double DF_GLOBE_DEGREES_PER_RADIUS = 90.0;

enum
{
	/* The deepest map tile level a globe reads: the tile store's own limit. */
	DF_GLOBE_MAX_TILE_LEVEL = 18,
	/* Maximum reduced mip levels held by df_globe_renderer. */
	DF_GLOBE_MAX_LEVELS = 16
};

/* The view rotation, with its sines and cosines taken once. */
typedef struct df_globe_projection
{
	ld_point center;
	double radius;
	double sin_lat;
	double cos_lat;
	double sin_lon;
	double cos_lon;
} df_globe_projection;

/* An unset view faces (0, 0). Note that df_gps spends +-180 longitude as its "no coordinate"
   sentinel, so a caller that computes a view must keep it off that value with
   df_globe_safe_longitude. */
df_globe_projection df_globe_projection_make(df_gps view, ld_point center, double radius);

/* View-space unit vector of a coordinate. z is positive toward the viewer, y up, x right. */
void df_globe_projection_view_vector(const df_globe_projection* self, double latitude_rad, double longitude_rad,
                                     double* out_x, double* out_y, double* out_z);

/* The pixel a coordinate lands on, or false when it faces away or coordinate is invalid.
   depth (may be null) receives the view-space z for foreshortening. */
bool df_globe_projection_project(const df_globe_projection* self, df_gps coordinate, ld_point* out_point,
                                 double* out_depth);

/* As df_globe_projection_project, for a point already turned into its world unit vector - x toward
   90 degrees east, y north and z toward the meridian. */
bool df_globe_projection_project_world(const df_globe_projection* self, const double world[3], ld_point* out_point,
                                       double* out_depth);

/* The rasteriser's inner call: pixel offset from the centre, in units of the radius, to lat/lon in
   radians. False outside the disc. */
bool df_globe_projection_unproject_unit(const df_globe_projection* self, double x, double y, double* out_lat_rad,
                                        double* out_lon_rad);

/* The coordinate a pixel shows, or false when the pixel is off the sphere. */
bool df_globe_projection_unproject(const df_globe_projection* self, ld_point loc, df_gps* out_gps);

/* df_gps spends +-180 as its "no coordinate" sentinel, so a view that lands on the date line is
   nudged to the nearest representable longitude inside (-180, 180). */
double df_globe_safe_longitude(double degrees);

/* A coordinate as the world unit vector df_globe_projection_project_world takes. */
void df_globe_world_vector(df_gps coordinate, double out_world[3]);

/* Longitude folded back into (-180, 180) so a view that keeps turning never accumulates a jump. */
double df_globe_wrap_longitude(double degrees);

/* Where a drag leaves the view. Dragging right turns the globe west; dragging down brings the
   north toward the centre. */
df_gps df_globe_view_from_drag(df_gps view, ld_point drag, double radius);

/* The view that puts coordinate at (unit_x, unit_y) of the disc (y up), choosing the upright view
   nearer current. False if off the disc, invalid coordinate, or parallel cannot reach unit_x. */
bool df_globe_view_placing(df_gps coordinate, double unit_x, double unit_y, df_gps current, df_gps* out_view);

/* The map tile level that holds about as many pixels around the equator as a globe of radius. */
double df_globe_tile_level(double radius);

/* The view a collection deserves on first sight: the count-weighted mean of its places as unit
   vectors. */
typedef struct df_globe_framer
{
	double x;
	double y;
	double z;
} df_globe_framer;

static inline void df_globe_framer_init(df_globe_framer* self)
{
	self->x = 0.0;
	self->y = 0.0;
	self->z = 0.0;
}

void df_globe_framer_add(df_globe_framer* self, df_gps coordinate, double weight);

/* Returns df_gps_empty() when nothing was added or the places cancel out. */
df_gps df_globe_framer_view(const df_globe_framer* self);

/* The bundled world map ships as flat-toned land over transparent water. Composites it once over
   deep water, with the source's alpha as coverage so coastlines stay smooth. Returns a retained
   df_image* (caller releases with df_image_release), or NULL if map is NULL. */
const df_image* df_globe_composite_water(const df_image* map);

/* Decodes the embedded world map PNG from app_resources.h and composites it over deep water.
   Returns a retained df_image* (caller releases with df_image_release), or NULL on failure. */
const df_image* df_globe_load_world_map(void);

/* Map tiles a globe drapes over its sphere where they are loaded. tile() may be called from
   several threads at once and returns a retained df_image* (which the renderer releases) or NULL.
   want() is called afterwards on the thread that called df_globe_renderer_render, in row order. */
typedef struct df_globe_tile_source
{
	void* ctx;
	int32_t (*max_level)(void* ctx);
	const df_image* (*tile)(void* ctx, int32_t z, int32_t x, int32_t y);
	void (*want)(void* ctx, int32_t z, int32_t x, int32_t y);
} df_globe_tile_source;

/* Software rasteriser wrapping an equirectangular world map around the sphere into a dd_image_slice
   (BGRA8). Holds retained references to the source and its area-reduced levels. */
typedef struct df_globe_renderer
{
	const df_image* levels[DF_GLOBE_MAX_LEVELS];
	size_t level_count;
} df_globe_renderer;

void df_globe_renderer_init(df_globe_renderer* self);
void df_globe_renderer_free(df_globe_renderer* self);

/* Sets the equirectangular source map and builds its area-reduced mip levels. source may be NULL
   to clear. Retains source. */
void df_globe_renderer_set_source(df_globe_renderer* self, const df_image* source);

static inline bool df_globe_renderer_is_ready(const df_globe_renderer* self)
{
	return self->level_count > 0;
}

/* Renders the globe into destination (BGRA8, caller owns). tiles may be NULL. dispatch may be NULL
   to run bands on the calling thread. Returns true on success. */
bool df_globe_renderer_render(const df_globe_renderer* self, dd_image_slice destination,
                              const df_globe_projection* projection, df_globe_tile_source* tiles,
                              const dd_dispatch* dispatch);

#ifdef __cplusplus
}
#endif

#endif
