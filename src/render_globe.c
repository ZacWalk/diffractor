// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Software rasteriser for the sidebar's and Explore's globes. Resamples an equirectangular
// world map onto an orthographic sphere for a given view, draping map tiles over it where Explore
// has them, into a surface the caller uploads as a texture. Backend-independent by construction: the
// pixels are the same under D3D11 and CPU rendering.

#include "render_globe.h"

#include "app_resources.h"
#include "libdesktop/draw/surface.h"
#include "libfiles/decode.h"

#include <float.h>
#include <math.h>
#include <string.h>

enum
{
	/* Pixels between exact evaluations of the sphere inverse. Everything between is interpolated in
	   source texel space, which is what keeps a drag affordable: the transcendentals cost a sixteenth
	   of what a per-pixel inverse would. */
	GLOBE_SEGMENT_PX = 16,
	/* Rows per parallel band. */
	GLOBE_BAND_ROWS = 16,
	/* Per-band tile stand-in cache slots. */
	GLOBE_TILE_CACHE_SLOTS = 64
};

/* Interpolating longitude across a segment stops being honest this close to a pole, where a step
   of one pixel can swing it most of the way round. Those segments are evaluated per pixel. */
static const double GLOBE_POLE_GUARD_RAD = 1.396; /* 80 degrees */

/* Light direction in the view plane. Keeping it out of the z axis makes the diffuse term linear in
   the pixel offset, so it costs a multiply rather than a square root. */
static const double GLOBE_LIGHT_X = -0.55;
static const double GLOBE_LIGHT_Y = 0.65;

static inline int32_t globe_round_i32(double v)
{
	return (int32_t)llround(v);
}

/* ---- Projection & Geometry ----------------------------------------------------------------------------------- */

df_globe_projection df_globe_projection_make(df_gps view, ld_point center, double radius)
{
	df_globe_projection p;
	p.center = center;
	p.radius = radius;
	const double lat = df_deg2rad(df_gps_is_valid(view) ? view.latitude : 0.0);
	const double lon = df_deg2rad(df_gps_is_valid(view) ? view.longitude : 0.0);
	p.sin_lat = sin(lat);
	p.cos_lat = cos(lat);
	p.sin_lon = sin(lon);
	p.cos_lon = cos(lon);
	return p;
}

void df_globe_projection_view_vector(const df_globe_projection* self, double latitude_rad, double longitude_rad,
                                     double* out_x, double* out_y, double* out_z)
{
	const double cos_p = cos(latitude_rad);
	const double wx = cos_p * sin(longitude_rad);
	const double wy = sin(latitude_rad);
	const double wz = cos_p * cos(longitude_rad);

	const double rx = wx * self->cos_lon - wz * self->sin_lon;
	const double rz = wx * self->sin_lon + wz * self->cos_lon;

	*out_x = rx;
	*out_y = wy * self->cos_lat - rz * self->sin_lat;
	*out_z = wy * self->sin_lat + rz * self->cos_lat;
}

bool df_globe_projection_project(const df_globe_projection* self, df_gps coordinate, ld_point* out_point,
                                 double* out_depth)
{
	if (!df_gps_is_valid(coordinate))
	{
		return false;
	}

	double x = 0.0;
	double y = 0.0;
	double z = 0.0;
	df_globe_projection_view_vector(self, df_deg2rad(coordinate.latitude), df_deg2rad(coordinate.longitude), &x, &y,
	                                &z);

	if (z <= DF_GLOBE_MIN_VISIBLE_Z)
	{
		return false;
	}
	if (out_depth != NULL)
	{
		*out_depth = z;
	}
	if (out_point != NULL)
	{
		out_point->x = self->center.x + globe_round_i32(x * self->radius);
		out_point->y = self->center.y - globe_round_i32(y * self->radius);
	}
	return true;
}

bool df_globe_projection_project_world(const df_globe_projection* self, const double world[3], ld_point* out_point,
                                       double* out_depth)
{
	const double rx = world[0] * self->cos_lon - world[2] * self->sin_lon;
	const double rz = world[0] * self->sin_lon + world[2] * self->cos_lon;
	const double y = world[1] * self->cos_lat - rz * self->sin_lat;
	const double z = world[1] * self->sin_lat + rz * self->cos_lat;

	if (z <= DF_GLOBE_MIN_VISIBLE_Z)
	{
		return false;
	}
	if (out_depth != NULL)
	{
		*out_depth = z;
	}
	if (out_point != NULL)
	{
		out_point->x = self->center.x + globe_round_i32(rx * self->radius);
		out_point->y = self->center.y - globe_round_i32(y * self->radius);
	}
	return true;
}

bool df_globe_projection_unproject_unit(const df_globe_projection* self, double x, double y, double* out_lat_rad,
                                        double* out_lon_rad)
{
	const double r2 = x * x + y * y;
	if (r2 > 1.0)
	{
		return false;
	}

	const double z = sqrt(1.0 - r2 > 0.0 ? 1.0 - r2 : 0.0);

	/* Undo the latitude rotation, then the longitude one; x is untouched by the first. */
	const double wy = y * self->cos_lat + z * self->sin_lat;
	const double rz = z * self->cos_lat - y * self->sin_lat;
	const double wx = x * self->cos_lon + rz * self->sin_lon;
	const double wz = rz * self->cos_lon - x * self->sin_lon;

	*out_lat_rad = asin(df_clamp_f64(wy, -1.0, 1.0));
	*out_lon_rad = atan2(wx, wz);
	return true;
}

bool df_globe_projection_unproject(const df_globe_projection* self, ld_point loc, df_gps* out_gps)
{
	if (self->radius <= 0.0)
	{
		return false;
	}

	double lat_rad = 0.0;
	double lon_rad = 0.0;
	if (!df_globe_projection_unproject_unit(self, (double)(loc.x - self->center.x) / self->radius,
	                                        (double)(self->center.y - loc.y) / self->radius, &lat_rad, &lon_rad))
	{
		return false;
	}

	*out_gps = df_gps_make(df_rad2deg(lat_rad), df_rad2deg(lon_rad));
	return true;
}

double df_globe_safe_longitude(double degrees)
{
	if (degrees >= (double)DF_GPS_INVALID_COORDINATE)
	{
		return nextafter(180.0, 0.0);
	}
	if (degrees <= -(double)DF_GPS_INVALID_COORDINATE)
	{
		return nextafter(-180.0, 0.0);
	}
	return degrees;
}

void df_globe_world_vector(df_gps coordinate, double out_world[3])
{
	const double latitude = df_deg2rad(coordinate.latitude);
	const double longitude = df_deg2rad(coordinate.longitude);
	const double cos_latitude = cos(latitude);
	out_world[0] = cos_latitude * sin(longitude);
	out_world[1] = sin(latitude);
	out_world[2] = cos_latitude * cos(longitude);
}

double df_globe_wrap_longitude(double degrees)
{
	degrees = fmod(degrees + 180.0, 360.0);
	if (degrees < 0.0)
	{
		degrees += 360.0;
	}
	return df_globe_safe_longitude(degrees - 180.0);
}

df_gps df_globe_view_from_drag(df_gps view, ld_point drag, double radius)
{
	if (radius <= 0.0)
	{
		return view;
	}

	const double degrees_per_pixel = DF_GLOBE_DEGREES_PER_RADIUS / radius;
	const double latitude = df_clamp_f64(view.latitude + (double)drag.y * degrees_per_pixel, -90.0, 90.0);
	const double longitude = df_globe_wrap_longitude(view.longitude - (double)drag.x * degrees_per_pixel);
	return df_gps_make(latitude, longitude);
}

bool df_globe_view_placing(df_gps coordinate, double unit_x, double unit_y, df_gps current, df_gps* out_view)
{
	const double r2 = unit_x * unit_x + unit_y * unit_y;
	if (!df_gps_is_valid(coordinate) || r2 > 1.0)
	{
		return false;
	}

	const double latitude = df_deg2rad(coordinate.latitude);
	const double longitude = df_deg2rad(coordinate.longitude);
	const double cos_latitude = cos(latitude);
	const double world_y = sin(latitude);
	const double unit_z = sqrt(1.0 - r2 > 0.0 ? 1.0 - r2 : 0.0);

	/* How far right a point sits is cos(latitude) sin(longitude - view longitude), so the parallel has
	   to be wide enough to reach it. */
	if (fabs(unit_x) > cos_latitude + 1e-12)
	{
		return false;
	}

	const double denom = cos_latitude > 1e-12 ? cos_latitude : 1e-12;
	const double turn = asin(df_clamp_f64(unit_x / denom, -1.0, 1.0));
	const double deltas[2] = {turn, DF_GLOBE_PI - turn};

	bool has_best = false;
	df_gps best = df_gps_empty();
	double best_reach = DBL_MAX;
	double best_distance = DBL_MAX;

	for (size_t i = 0; i < 2; ++i)
	{
		const double delta = deltas[i];
		/* Turning by the view latitude carries (world_y, depth) onto (unit_y, unit_z). */
		const double depth = cos_latitude * cos(delta);
		double view_latitude = atan2(unit_z, unit_y) - atan2(depth, world_y);
		while (view_latitude > DF_GLOBE_PI)
		{
			view_latitude -= 2.0 * DF_GLOBE_PI;
		}
		while (view_latitude <= -DF_GLOBE_PI)
		{
			view_latitude += 2.0 * DF_GLOBE_PI;
		}

		/* How far past a pole the view would have to tip; zero for every upright answer. */
		const double abs_vlat = fabs(view_latitude);
		const double reach = abs_vlat > DF_GLOBE_PI / 2.0 ? abs_vlat - DF_GLOBE_PI / 2.0 : 0.0;
		const df_gps candidate = df_gps_make(df_rad2deg(
												 df_clamp_f64(view_latitude, -DF_GLOBE_PI / 2.0, DF_GLOBE_PI / 2.0)),
		                                     df_globe_wrap_longitude(df_rad2deg(longitude - delta)));
		const double distance = df_gps_is_valid(current) ? df_gps_distance_km(current, candidate) : 0.0;

		if (!has_best || reach < best_reach - 1e-12 || (fabs(reach - best_reach) <= 1e-12 && distance < best_distance))
		{
			best = candidate;
			best_reach = reach;
			best_distance = distance;
			has_best = true;
		}
	}

	if (has_best && out_view != NULL)
	{
		*out_view = best;
	}
	return has_best;
}

double df_globe_tile_level(double radius)
{
	const double v = 2.0 * DF_GLOBE_PI * radius / 256.0;
	return log2(v > 1.0 ? v : 1.0);
}

void df_globe_framer_add(df_globe_framer* self, df_gps coordinate, double weight)
{
	if (!df_gps_is_valid(coordinate) || weight <= 0.0)
	{
		return;
	}

	const double lat = df_deg2rad(coordinate.latitude);
	const double lon = df_deg2rad(coordinate.longitude);
	const double cos_lat = cos(lat);

	self->x += weight * cos_lat * sin(lon);
	self->y += weight * sin(lat);
	self->z += weight * cos_lat * cos(lon);
}

df_gps df_globe_framer_view(const df_globe_framer* self)
{
	const double length = sqrt(self->x * self->x + self->y * self->y + self->z * self->z);
	if (length < 1e-9)
	{
		return df_gps_empty();
	}

	return df_gps_make(df_rad2deg(asin(df_clamp_f64(self->y / length, -1.0, 1.0))),
	                   df_globe_safe_longitude(df_rad2deg(atan2(self->x, self->z))));
}

/* ---- Software Rasteriser ------------------------------------------------------------------------------------- */

typedef struct globe_sample_point
{
	double u; /* source column, in level-0 texels */
	double v; /* source row, in level-0 texels */
	double longitude;
	double my; /* Web Mercator y, as a fraction of the world from its north edge */
} globe_sample_point;

typedef struct globe_source_level
{
	const uint8_t* pixels;
	size_t stride;
	int32_t cx;
	int32_t cy;
} globe_source_level;

/* Scales the three colour bytes by a Q8 factor without caring which of them is red. Alpha is
   the caller's answer, not the source's. */
static inline uint32_t globe_modulate(uint32_t c, uint32_t shade_q8, uint32_t alpha)
{
	const uint32_t rb = (((c & UINT32_C(0x00FF00FF)) * shade_q8) >> 8) & UINT32_C(0x00FF00FF);
	const uint32_t g = (((c & UINT32_C(0x0000FF00)) * shade_q8) >> 8) & UINT32_C(0x0000FF00);
	return (alpha << 24) | rb | g;
}

/* Two colours blended with a Q8 weight, a channel pair at a time. The weights sum to 256, so
   each 16 bit lane peaks at 255*256 and nothing carries into its neighbour. */
static inline uint32_t globe_blend_q8(uint32_t c1, uint32_t c2, uint32_t t)
{
	const uint32_t inverse = 256u - t;
	const uint32_t rb = ((((c1 & UINT32_C(0x00FF00FF)) * inverse) + ((c2 & UINT32_C(0x00FF00FF)) * t)) >> 8) &
	                    UINT32_C(0x00FF00FF);
	const uint32_t ga = ((((c1 >> 8) & UINT32_C(0x00FF00FF)) * inverse) + (((c2 >> 8) & UINT32_C(0x00FF00FF)) * t)) &
	                    UINT32_C(0xFF00FF00);
	return rb | ga;
}

static inline uint32_t globe_sample_bilinear(const globe_source_level* level, double u, double v)
{
	const double u_floor = floor(u);
	const double v_floor = floor(v);
	const uint32_t u_frac = (uint32_t)((u - u_floor) * 256.0) & 0xFFu;
	const uint32_t v_frac = (uint32_t)((v - v_floor) * 256.0) & 0xFFu;

	/* The map wraps in longitude and stops at the poles. */
	int32_t x0 = (int32_t)u_floor % level->cx;
	if (x0 < 0)
	{
		x0 += level->cx;
	}
	const int32_t x1 = (x0 + 1 == level->cx) ? 0 : x0 + 1;
	const int32_t y0 = df_clamp_i32((int32_t)v_floor, 0, level->cy - 1);
	const int32_t y1 = df_min_i32(y0 + 1, level->cy - 1);

	const uint32_t* line0 = (const uint32_t*)(level->pixels + (size_t)y0 * level->stride);
	const uint32_t* line1 = (const uint32_t*)(level->pixels + (size_t)y1 * level->stride);

	return globe_blend_q8(globe_blend_q8(line0[x0], line0[x1], u_frac), globe_blend_q8(line1[x0], line1[x1], u_frac),
	                      v_frac);
}

/* A tile is sampled at its texel centres and held at its own edge: its neighbour may not be loaded, and
   the edge texel is the nearer colour anyway. */
static inline uint32_t globe_sample_tile(const df_image* tile, double u, double v)
{
	const int32_t cx = tile->pixels.width;
	const int32_t cy = tile->pixels.height;
	const double x = df_clamp_f64(u - 0.5, 0.0, (double)(cx - 1));
	const double y = df_clamp_f64(v - 0.5, 0.0, (double)(cy - 1));
	const int32_t x0 = (int32_t)x;
	const int32_t y0 = (int32_t)y;
	const int32_t x1 = df_min_i32(x0 + 1, cx - 1);
	const int32_t y1 = df_min_i32(y0 + 1, cy - 1);
	const uint32_t x_frac = (uint32_t)((x - (double)x0) * 256.0) & 0xFFu;
	const uint32_t y_frac = (uint32_t)((y - (double)y0) * 256.0) & 0xFFu;

	const uint32_t* line0 = (const uint32_t*)(tile->pixels.pixels + (ptrdiff_t)y0 * tile->pixels.stride);
	const uint32_t* line1 = (const uint32_t*)(tile->pixels.pixels + (ptrdiff_t)y1 * tile->pixels.stride);

	return globe_blend_q8(globe_blend_q8(line0[x0], line0[x1], x_frac), globe_blend_q8(line1[x0], line1[x1], x_frac),
	                      y_frac) |
	       UINT32_C(0xFF000000);
}

static inline double globe_mercator_y(double latitude_rad)
{
	return (1.0 - asinh(tan(latitude_rad)) / DF_GLOBE_PI) / 2.0;
}

typedef struct globe_tile_address
{
	int32_t z;
	int32_t x;
	int32_t y;
} globe_tile_address;

typedef struct globe_tile_stand_in
{
	int32_t z;
	int32_t x;
	int32_t y;
	const df_image* surface; /* the tile, or the ancestor `up` levels above it */
	int32_t up;
	const df_image* quarters[4]; /* left to right, then top to bottom */
} globe_tile_stand_in;

typedef struct globe_tile_reader
{
	df_globe_tile_source* source;
	globe_tile_stand_in found[GLOBE_TILE_CACHE_SLOTS];
	size_t current;
	df_array wanted; /* globe_tile_address */
} globe_tile_reader;

static void globe_tile_stand_in_release(globe_tile_stand_in* s)
{
	df_image_release(s->surface);
	s->surface = NULL;
	for (size_t q = 0; q < 4; ++q)
	{
		df_image_release(s->quarters[q]);
		s->quarters[q] = NULL;
	}
	s->z = -1;
	s->x = 0;
	s->y = 0;
	s->up = 0;
}

static void globe_tile_reader_init(globe_tile_reader* self, df_globe_tile_source* source)
{
	memset(self, 0, sizeof *self);
	self->source = source;
	for (size_t i = 0; i < GLOBE_TILE_CACHE_SLOTS; ++i)
	{
		self->found[i].z = -1;
	}
	df_array_init(&self->wanted, sizeof(globe_tile_address));
}

static void globe_tile_reader_free(globe_tile_reader* self)
{
	for (size_t i = 0; i < GLOBE_TILE_CACHE_SLOTS; ++i)
	{
		globe_tile_stand_in_release(&self->found[i]);
	}
	df_array_free(&self->wanted);
}

static void globe_tile_reader_push_want(globe_tile_reader* self, int32_t z, int32_t x, int32_t y)
{
	globe_tile_address* addr = (globe_tile_address*)df_array_push(&self->wanted);
	if (addr != NULL)
	{
		addr->z = z;
		addr->x = x;
		addr->y = y;
	}
}

static size_t globe_tile_reader_resolve(globe_tile_reader* self, int32_t z, int32_t x, int32_t y)
{
	const size_t i = ((size_t)(uint32_t)x * UINT32_C(73856093) ^ (size_t)(uint32_t)y * UINT32_C(19349663) ^
	                  (size_t)(uint32_t)z * UINT32_C(83492791)) %
	                 GLOBE_TILE_CACHE_SLOTS;
	globe_tile_stand_in* r = &self->found[i];
	if (r->z == z && r->x == x && r->y == y)
	{
		return i;
	}

	globe_tile_stand_in_release(r);
	r->z = z;
	r->x = x;
	r->y = y;
	globe_tile_reader_push_want(self, z, x, y);

	const df_image* found = self->source->tile(self->source->ctx, z, x, y);
	if (found != NULL && found->pixels.pixels != NULL && found->pixels.width > 0 && found->pixels.height > 0)
	{
		r->surface = found;
		return i;
	}
	df_image_release(found);

	if (z < DF_GLOBE_MAX_TILE_LEVEL)
	{
		size_t q_count = 0;
		for (int32_t q = 0; q < 4; ++q)
		{
			const int32_t fz = z + 1;
			const int32_t fx = x * 2 + (q & 1);
			const int32_t fy = y * 2 + (q >> 1);
			const df_image* qfound = self->source->tile(self->source->ctx, fz, fx, fy);
			if (qfound != NULL && qfound->pixels.pixels != NULL && qfound->pixels.width > 0 &&
			    qfound->pixels.height > 0)
			{
				r->quarters[q] = qfound;
				globe_tile_reader_push_want(self, fz, fx, fy);
				++q_count;
			}
			else
			{
				df_image_release(qfound);
			}
		}

		if (q_count == 4)
		{
			return i;
		}
	}

	for (int32_t up = 1; up <= z; ++up)
	{
		const int32_t az = z - up;
		const int32_t ax = x >> up;
		const int32_t ay = y >> up;
		const df_image* afound = self->source->tile(self->source->ctx, az, ax, ay);
		if (afound != NULL && afound->pixels.pixels != NULL && afound->pixels.width > 0 && afound->pixels.height > 0)
		{
			r->surface = afound;
			r->up = up;
			globe_tile_reader_push_want(self, az, ax, ay);
			break;
		}
		df_image_release(afound);
	}

	return i;
}

static uint32_t globe_sample_within(const df_image* tile, double fx, double fy)
{
	return globe_sample_tile(tile, fx * (double)tile->pixels.width, fy * (double)tile->pixels.height);
}

static bool globe_tile_reader_sample(globe_tile_reader* self, int32_t z, double mx, double my, uint32_t* out_color)
{
	if (my < 0.0 || my >= 1.0)
	{
		return false;
	}

	const int32_t tiles = 1 << z;
	const double tx = (mx - floor(mx)) * (double)tiles;
	const double ty = my * (double)tiles;
	const int32_t x = df_min_i32((int32_t)tx, tiles - 1);
	const int32_t y = df_min_i32((int32_t)ty, tiles - 1);

	const globe_tile_stand_in* c = &self->found[self->current];
	if (c->z != z || c->x != x || c->y != y)
	{
		self->current = globe_tile_reader_resolve(self, z, x, y);
	}
	const globe_tile_stand_in* r = &self->found[self->current];
	const double fx = tx - (double)x;
	const double fy = ty - (double)y;

	if (r->surface != NULL && r->up == 0)
	{
		*out_color = globe_sample_within(r->surface, fx, fy);
		return true;
	}

	const int32_t q = (fx >= 0.5 ? 1 : 0) + (fy >= 0.5 ? 2 : 0);
	if (r->quarters[q] != NULL)
	{
		*out_color = globe_sample_within(r->quarters[q], fx * 2.0 - (double)(q & 1), fy * 2.0 - (double)(q >> 1));
		return true;
	}

	if (r->surface == NULL)
	{
		return false;
	}

	const int32_t scale = 1 << r->up;
	*out_color = globe_sample_within(r->surface, ((double)(x & (scale - 1)) + fx) / (double)scale,
	                                 ((double)(y & (scale - 1)) + fy) / (double)scale);
	return true;
}

static inline uint32_t globe_lerp_bgr(uint32_t c0, uint32_t c1, uint32_t alpha)
{
	const uint32_t inv = 255u - alpha;
	const uint32_t b = ((c0 & 0xFFu) * inv + (c1 & 0xFFu) * alpha) / 255u;
	const uint32_t g = (((c0 >> 8) & 0xFFu) * inv + ((c1 >> 8) & 0xFFu) * alpha) / 255u;
	const uint32_t r = (((c0 >> 16) & 0xFFu) * inv + ((c1 >> 16) & 0xFFu) * alpha) / 255u;
	return b | (g << 8) | (r << 16);
}

const df_image* df_globe_composite_water(const df_image* map)
{
	if (map == NULL)
	{
		return NULL;
	}
	if (map->pixels.pixels == NULL || map->pixels.width <= 0 || map->pixels.height <= 0)
	{
		return df_image_retain(map);
	}

	const int32_t width = map->pixels.width;
	const int32_t height = map->pixels.height;
	df_image* result = df_image_create(DD_PIXEL_BGRA8, width, height);
	if (result == NULL)
	{
		return df_image_retain(map);
	}

	/* Land is one flat tone, so its colour is whatever the first opaque pixel carries. */
	uint32_t land = UINT32_C(0x00808080);
	bool found_land = false;

	for (int32_t y = 0; y < height && !found_land; ++y)
	{
		const uint32_t* line = (const uint32_t*)(map->pixels.pixels + (ptrdiff_t)y * map->pixels.stride);
		for (int32_t x = 0; x < width; ++x)
		{
			if ((line[x] >> 24) == 255u)
			{
				land = line[x] & UINT32_C(0x00FFFFFF);
				found_land = true;
				break;
			}
		}
	}

	/* Water rgb(19, 38, 64) in BGRA8: B=64, G=38, R=19. */
	const uint32_t water = UINT32_C(0x00132640);

	for (int32_t y = 0; y < height; ++y)
	{
		const uint32_t* source = (const uint32_t*)(map->pixels.pixels + (ptrdiff_t)y * map->pixels.stride);
		uint32_t* destination = (uint32_t*)(result->pixels.pixels + (ptrdiff_t)y * result->pixels.stride);

		for (int32_t x = 0; x < width; ++x)
		{
			const uint32_t alpha = source[x] >> 24;
			destination[x] = globe_lerp_bgr(water, land, alpha) | UINT32_C(0xFF000000);
		}
	}

	return result;
}

typedef struct globe_png_sink_ctx
{
	df_image* image;
} globe_png_sink_ctx;

static dd_image_slice globe_png_allocate(void* ctx, const lf_frame_info* frame)
{
	globe_png_sink_ctx* s = (globe_png_sink_ctx*)ctx;
	s->image = df_image_create(frame->format, (int32_t)frame->width, (int32_t)frame->height);
	if (s->image == NULL)
	{
		dd_image_slice empty;
		memset(&empty, 0, sizeof empty);
		return empty;
	}
	return s->image->pixels;
}

const df_image* df_globe_load_world_map(void)
{
	const dd_view_u8 png_bytes = df_resource_map_png();
	if (png_bytes.p == NULL || png_bytes.len == 0)
	{
		return NULL;
	}

	dd_view_file vf;
	vf.bytes = png_bytes;
	const dd_file_reader reader = dd_view_file_reader(&vf);

	lf_decode_options opts = lf_decode_options_default();
	opts.source_format = LF_IMAGE_FORMAT_PNG;

	globe_png_sink_ctx sink_ctx;
	sink_ctx.image = NULL;

	lf_image_sink sink;
	memset(&sink, 0, sizeof sink);
	sink.ctx = &sink_ctx;
	sink.allocate = globe_png_allocate;

	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 0);
	lf_decode_outcome outcome;
	memset(&outcome, 0, sizeof outcome);
	dd_error error;
	memset(&error, 0, sizeof error);

	const dd_status st = lf_decode(&reader, &opts, df_alloc(), &scratch, &sink, &outcome, &error);
	dd_arena_free(&scratch);

	if (st != DD_OK || sink_ctx.image == NULL)
	{
		df_image_release(sink_ctx.image);
		return NULL;
	}

	const df_image* composited = df_globe_composite_water(sink_ctx.image);
	df_image_release(sink_ctx.image);
	return composited;
}

void df_globe_renderer_init(df_globe_renderer* self)
{
	memset(self, 0, sizeof *self);
}

void df_globe_renderer_free(df_globe_renderer* self)
{
	for (size_t i = 0; i < self->level_count; ++i)
	{
		df_image_release(self->levels[i]);
		self->levels[i] = NULL;
	}
	self->level_count = 0;
}

void df_globe_renderer_set_source(df_globe_renderer* self, const df_image* source)
{
	df_globe_renderer_free(self);

	if (source == NULL || source->pixels.pixels == NULL || source->pixels.width <= 0 || source->pixels.height <= 0)
	{
		return;
	}

	self->levels[0] = df_image_retain(source);
	self->level_count = 1;

	ld_size extent = {source->pixels.width, source->pixels.height};
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 0);

	/* Reduced copies pay for themselves at the limb, where a screen pixel can span dozens of
	   source texels and point sampling crawls while the user drags. */
	while (extent.width > 64 && extent.height > 32 && self->level_count < DF_GLOBE_MAX_LEVELS)
	{
		const ld_size next = {extent.width / 2, extent.height / 2};
		df_image* reduced = df_image_create(source->pixels.format, next.width, next.height);
		if (reduced == NULL)
		{
			break;
		}
		if (draw_surface_area_downscale(df_image_view(self->levels[self->level_count - 1]), &scratch,
		                                reduced->pixels) != DD_OK)
		{
			df_image_release(reduced);
			break;
		}
		self->levels[self->level_count] = reduced;
		self->level_count += 1;
		extent = next;
	}

	dd_arena_free(&scratch);
}

typedef struct globe_band
{
	int32_t y_start;
	globe_tile_reader reader;
} globe_band;

typedef struct globe_render_ctx
{
	const df_globe_renderer* renderer;
	dd_image_slice destination;
	const df_globe_projection* projection;
	double source_cx;
	double source_cy;
	int32_t max_level;
	int32_t max_tile_level;
	bool draws_tiles;
	int32_t y_first;
	int32_t y_last;
	double feather_from;
	globe_band* bands;
} globe_render_ctx;

static bool globe_to_sample(const globe_render_ctx* ctx, double ux, double uy, globe_sample_point* out,
                            double* out_latitude)
{
	double lat = 0.0;
	double lon = 0.0;
	if (!df_globe_projection_unproject_unit(ctx->projection, ux, uy, &lat, &lon))
	{
		return false;
	}
	*out_latitude = lat;
	out->longitude = lon;
	out->u = (lon / (2.0 * DF_GLOBE_PI) + 0.5) * ctx->source_cx;
	out->v = (0.5 - lat / DF_GLOBE_PI) * ctx->source_cy;
	if (ctx->draws_tiles)
	{
		out->my = globe_mercator_y(lat);
	}
	else
	{
		out->my = 0.0;
	}
	return true;
}

static void globe_draw_row(const globe_render_ctx* ctx, int32_t y, globe_tile_reader* reader)
{
	const double radius = ctx->projection->radius;
	const ld_point center = ctx->projection->center;
	const int32_t dims_cx = ctx->destination.width;

	const double uy = (double)(center.y - y) / radius;
	const double row_half = 1.0 - uy * uy;
	if (row_half <= 0.0)
	{
		return;
	}

	const double half_width = sqrt(row_half);
	const int32_t x_first = df_max_i32(0, (int32_t)ceil((double)center.x - half_width * radius));
	const int32_t x_last = df_min_i32(dims_cx - 1, (int32_t)floor((double)center.x + half_width * radius));
	if (x_first > x_last)
	{
		return;
	}

	uint32_t* line = (uint32_t*)(ctx->destination.pixels + (ptrdiff_t)y * ctx->destination.stride);
	const double uy2 = uy * uy;
	int32_t tile_level = ctx->max_tile_level;

	for (int32_t x = x_first; x <= x_last;)
	{
		const int32_t x_end = df_min_i32(x + GLOBE_SEGMENT_PX, x_last);
		const int32_t span = x_end - x;

		const double ux_begin = df_clamp_f64((double)(x - center.x) / radius, -half_width, half_width);
		const double ux_end = df_clamp_f64((double)(x_end - center.x) / radius, -half_width, half_width);

		globe_sample_point begin;
		globe_sample_point end;
		double lat_begin = 0.0;
		double lat_end = 0.0;

		if (!globe_to_sample(ctx, ux_begin, uy, &begin, &lat_begin) ||
		    !globe_to_sample(ctx, ux_end, uy, &end, &lat_end))
		{
			x = x_end + 1;
			continue;
		}

		/* Unwrap so a segment straddling the date line interpolates through it instead of
		   sweeping the whole map backwards. */
		double end_longitude = end.longitude;
		while (end_longitude - begin.longitude > DF_GLOBE_PI)
		{
			end_longitude -= 2.0 * DF_GLOBE_PI;
		}
		while (end_longitude - begin.longitude < -DF_GLOBE_PI)
		{
			end_longitude += 2.0 * DF_GLOBE_PI;
		}
		end.u = (end_longitude / (2.0 * DF_GLOBE_PI) + 0.5) * ctx->source_cx;

		const bool exact = span == 0 || fabs(lat_begin) > GLOBE_POLE_GUARD_RAD || fabs(lat_end) > GLOBE_POLE_GUARD_RAD;

		/* How much of the map one screen pixel covers here chooses the reduced copy to read. */
		int32_t level_index = 0;

		if (span > 0)
		{
			const double du = fabs(end.u - begin.u);
			const double dv = fabs(end.v - begin.v);
			const double texels_per_pixel = (du > dv ? du : dv) / (double)span;
			if (texels_per_pixel > 1.0)
			{
				level_index = df_clamp_i32((int32_t)log2(texels_per_pixel), 0, ctx->max_level);
			}

			/* And how much of the world it covers chooses the tile level: the one whose texels are
			   about a pixel each here, finer toward the centre and coarser toward the limb. */
			if (ctx->draws_tiles)
			{
				const double wu = du / ctx->source_cx;
				const double wmy = fabs(end.my - begin.my);
				const double world_per_pixel = (wu > wmy ? wu : wmy) / (double)span;
				tile_level = world_per_pixel > 0.0
				                 ? df_clamp_i32(globe_round_i32(-log2(world_per_pixel * 256.0)), 0, ctx->max_tile_level)
				                 : ctx->max_tile_level;
			}
		}

		const df_image* level = ctx->renderer->levels[level_index];
		const globe_source_level texels = {level->pixels.pixels, (size_t)level->pixels.stride, level->pixels.width,
		                                   level->pixels.height};
		const double level_scale = (double)texels.cx / ctx->source_cx;
		const double level_scale_y = (double)texels.cy / ctx->source_cy;

		for (int32_t px = x; px <= x_end; ++px)
		{
			const double ux = df_clamp_f64((double)(px - center.x) / radius, -half_width, half_width);
			globe_sample_point at = begin;

			if (exact)
			{
				double lat = 0.0;
				if (!globe_to_sample(ctx, ux, uy, &at, &lat))
				{
					continue;
				}
			}
			else
			{
				const double t = (double)(px - x) / (double)span;
				at.u = begin.u + (end.u - begin.u) * t;
				at.v = begin.v + (end.v - begin.v) * t;
				at.my = begin.my + (end.my - begin.my) * t;
			}

			const double r2 = ux * ux + uy2;
			const double diffuse = ux * GLOBE_LIGHT_X + uy * GLOBE_LIGHT_Y;

			/* Never brighter than the map itself: the Q8 modulate has no headroom above 1.0,
			   and a globe that only darkens keeps the map's own colours where the light is. */
			const double shade = df_clamp_f64((1.0 + 0.55 * diffuse) * (1.0 - 0.25 * r2 * r2), 0.18, 1.0);

			uint32_t shade_q8 = (uint32_t)(shade * 256.0);
			uint32_t alpha = 255u;

			if (r2 > ctx->feather_from)
			{
				const double coverage = (1.0 - sqrt(r2)) * radius + 0.5;
				const int32_t covered = globe_round_i32(coverage * 255.0);
				if (covered <= 0)
				{
					continue;
				}

				alpha = (uint32_t)df_min_i32(covered, 255);

				/* Premultiplied at the limb, matching what the chart rasterisers do where their
				   silhouettes fade to nothing. */
				shade_q8 = shade_q8 * alpha / 255u;
			}

			uint32_t color = 0;
			if (!ctx->draws_tiles ||
			    !globe_tile_reader_sample(reader, tile_level, at.u / ctx->source_cx, at.my, &color))
			{
				color = globe_sample_bilinear(&texels, at.u * level_scale, at.v * level_scale_y);
			}
			line[px] = globe_modulate(color, shade_q8, alpha);
		}

		x = x_end + 1;
	}
}

static void globe_draw_band_task(void* task_ctx, size_t task_index, uint32_t worker)
{
	(void)worker;
	globe_render_ctx* ctx = (globe_render_ctx*)task_ctx;
	globe_band* band = &ctx->bands[task_index];
	const int32_t last = df_min_i32(band->y_start + GLOBE_BAND_ROWS, ctx->destination.height);
	const size_t row_bytes = (size_t)ctx->destination.stride;

	for (int32_t y = band->y_start; y < last; ++y)
	{
		memset(ctx->destination.pixels + (ptrdiff_t)y * ctx->destination.stride, 0, row_bytes);
		if (y >= ctx->y_first && y <= ctx->y_last)
		{
			globe_draw_row(ctx, y, &band->reader);
		}
	}
}

bool df_globe_renderer_render(const df_globe_renderer* self, dd_image_slice destination,
                              const df_globe_projection* projection, df_globe_tile_source* tiles,
                              const dd_dispatch* dispatch)
{
	if (self->level_count == 0 || projection == NULL)
	{
		return false;
	}

	const double radius = projection->radius;
	const ld_point center = projection->center;

	if (radius < 2.0 || destination.width < 1 || destination.height < 1 || destination.pixels == NULL)
	{
		return false;
	}

	const df_image* source = self->levels[0];
	const int32_t tile_source_max = tiles != NULL ? tiles->max_level(tiles->ctx) : -1;
	const int32_t max_tile_level = tiles != NULL ? df_min_i32(tile_source_max, (int32_t)DF_GLOBE_MAX_TILE_LEVEL) : -1;
	const bool draws_tiles = max_tile_level >= 0;

	const int32_t radius_px = (int32_t)floor(radius);
	const int32_t y_first = df_max_i32(0, center.y - radius_px);
	const int32_t y_last = df_min_i32(destination.height - 1, center.y + radius_px);
	const double feather_from = (radius - 1.5) * (radius - 1.5) / (radius * radius);

	const size_t band_count = (size_t)((destination.height + GLOBE_BAND_ROWS - 1) / GLOBE_BAND_ROWS);
	const dd_allocator* alloc = df_alloc();
	const size_t bands_bytes = band_count * sizeof(globe_band);
	globe_band* bands = (globe_band*)dd_alloc(alloc, bands_bytes);
	if (bands == NULL)
	{
		return false;
	}

	for (size_t i = 0; i < band_count; ++i)
	{
		bands[i].y_start = (int32_t)i * GLOBE_BAND_ROWS;
		globe_tile_reader_init(&bands[i].reader, tiles);
	}

	globe_render_ctx ctx;
	ctx.renderer = self;
	ctx.destination = destination;
	ctx.projection = projection;
	ctx.source_cx = (double)source->pixels.width;
	ctx.source_cy = (double)source->pixels.height;
	ctx.max_level = (int32_t)(self->level_count - 1);
	ctx.max_tile_level = max_tile_level;
	ctx.draws_tiles = draws_tiles;
	ctx.y_first = y_first;
	ctx.y_last = y_last;
	ctx.feather_from = feather_from;
	ctx.bands = bands;

	dd_dispatch_run(dispatch, band_count, globe_draw_band_task, &ctx);

	if (draws_tiles)
	{
		for (size_t i = 0; i < band_count; ++i)
		{
			const globe_tile_address* addrs = (const globe_tile_address*)bands[i].reader.wanted.p;
			for (size_t j = 0; j < bands[i].reader.wanted.count; ++j)
			{
				tiles->want(tiles->ctx, addrs[j].z, addrs[j].x, addrs[j].y);
			}
		}
	}

	for (size_t i = 0; i < band_count; ++i)
	{
		globe_tile_reader_free(&bands[i].reader);
	}
	dd_free(alloc, bands, bands_bytes);

	return true;
}
