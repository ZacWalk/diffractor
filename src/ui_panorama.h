// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The geometry of looking around inside an equirectangular panorama - the camera the user
// turns, the field-of-view ladder that replaces the zoom ladder while projected, and where a
// direction lands in the file's pixels. What patch of the sphere a file holds is the metadata
// layer's answer (df_panorama_geometry). libdesktop's C draw library renders the camera in software.

#ifndef DF_UI_PANORAMA_H
#define DF_UI_PANORAMA_H

#include "df_base.h"
#include "libdesktop/draw/panorama.h"
#include "model_property.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

static const double DF_PANORAMA_PI = 3.14159265358979323846;

/*
   A file says which patch of the sphere it holds, in GPano's terms, and df_panorama_geometry
   records it. Everything here works in that space, so a 360 x 60 degree strip and a complete
   sphere are the same object with different numbers.
*/

/* True when the pixels close the circle, which is what decides whether sampling wraps in longitude
   or stops at an edge. Within a texel of the full turn counts: writers round these numbers, and a
   file one pixel short of 360 is still seamless - sampled without wrapping it shows a hard line at
   the join. */
static inline bool df_panorama_wraps_longitude(const df_panorama_geometry* g)
{
	return g->cropped_left <= 1 && g->cropped_width >= g->full_width - 2;
}

/* The denominators come straight from the file. A zero one yields an infinity that the longitude
   wrap below spins on forever, so an undeclared extent reads as the whole sphere rather than as a
   hang - the geometry is rejected upstream, and this is what stops a future caller reaching it. */
static inline double df_panorama_longitude_at_left(const df_panorama_geometry* g)
{
	if (g->full_width <= 0)
	{
		return -DF_PANORAMA_PI;
	}
	return (double)g->cropped_left * 2.0 * DF_PANORAMA_PI / (double)g->full_width - DF_PANORAMA_PI;
}

static inline double df_panorama_longitude_span(const df_panorama_geometry* g)
{
	if (g->full_width <= 0)
	{
		return 2.0 * DF_PANORAMA_PI;
	}
	return (double)g->cropped_width * 2.0 * DF_PANORAMA_PI / (double)g->full_width;
}

static inline double df_panorama_latitude_at_top(const df_panorama_geometry* g)
{
	if (g->full_height <= 0)
	{
		return DF_PANORAMA_PI / 2.0;
	}
	return DF_PANORAMA_PI / 2.0 - (double)g->cropped_top * DF_PANORAMA_PI / (double)g->full_height;
}

static inline double df_panorama_latitude_span(const df_panorama_geometry* g)
{
	if (g->full_height <= 0)
	{
		return DF_PANORAMA_PI;
	}
	return (double)g->cropped_height * DF_PANORAMA_PI / (double)g->full_height;
}

/* Where the file's own pixels are centred on the sphere, which is where the camera starts: a
   half-sphere panorama must open looking at itself rather than at the empty side. */
static inline double df_panorama_center_longitude(const df_panorama_geometry* g)
{
	return df_panorama_longitude_at_left(g) + df_panorama_longitude_span(g) / 2.0;
}

static inline double df_panorama_center_latitude(const df_panorama_geometry* g)
{
	return df_panorama_latitude_at_top(g) - df_panorama_latitude_span(g) / 2.0;
}

/* The source texel a direction lands on, in the file's own pixels, or false when the direction
   points at sphere the file does not hold. Longitude is wrapped into the crop first, so a full
   circle has no seam to fall through. Writes *u and *v. Any thread. */
bool df_panorama_texel_at(const df_panorama_geometry* g, double longitude, double latitude, double* u, double* v);

/*
   The camera, and the only three numbers the user changes: which way it faces and how much of the
   sphere it takes in. Scale has no meaning inside a sphere - there is no pixel to be one-to-one
   with - so the ladder is a field of view and the readout says degrees.
*/

static const double DF_PANORAMA_DEFAULT_FOV_DEG = 85.0;
static const double DF_PANORAMA_MIN_FOV_DEG = 9.0;
static const double DF_PANORAMA_MAX_FOV_DEG = 120.0;

enum
{
	DF_PANORAMA_FOV_LADDER_COUNT = 13
};

/* Coarse at the wide end where a step has to be large to be felt, fine at the narrow end where it
   does not. The widest stop is the floor: stepping out from it leaves the projection entirely,
   which is the same shape as zoom.md L2 stepping out to Fit. */
extern const double df_panorama_fov_ladder_deg[DF_PANORAMA_FOV_LADDER_COUNT];

typedef struct df_panorama_view
{
	double yaw;
	double pitch;
	double fov;
} df_panorama_view;

typedef struct df_panorama_camera_basis
{
	double tan_half_fov;
	double sin_pitch;
	double cos_pitch;
	double sin_yaw;
	double cos_yaw;
} df_panorama_camera_basis;

/* Initializes self to facing (0, 0) at DF_PANORAMA_DEFAULT_FOV_DEG. */
static inline void df_panorama_view_init(df_panorama_view* self)
{
	self->yaw = 0.0;
	self->pitch = 0.0;
	self->fov = DF_PANORAMA_DEFAULT_FOV_DEG * DF_PANORAMA_PI / 180.0;
}

static inline double df_panorama_view_yaw(const df_panorama_view* self)
{
	return self->yaw;
}

static inline double df_panorama_view_pitch(const df_panorama_view* self)
{
	return self->pitch;
}

static inline double df_panorama_view_fov(const df_panorama_view* self)
{
	return self->fov;
}

static inline double df_panorama_view_fov_degrees(const df_panorama_view* self)
{
	return self->fov * 180.0 / DF_PANORAMA_PI;
}

/* Looking straight up and straight down are both reachable, and neither rolls past. Yaw is left
   unwrapped in the setter and normalised here, so a long drag does not accumulate a value that
   loses precision. */
static inline void df_panorama_view_look_at(df_panorama_view* self, double yaw, double pitch)
{
	self->yaw = remainder(yaw, 2.0 * DF_PANORAMA_PI);
	self->pitch = df_clamp_f64(pitch, -DF_PANORAMA_PI / 2.0, DF_PANORAMA_PI / 2.0);
}

static inline void df_panorama_view_set_fov(df_panorama_view* self, double radians)
{
	self->fov = df_clamp_f64(radians, DF_PANORAMA_MIN_FOV_DEG * DF_PANORAMA_PI / 180.0,
	                         DF_PANORAMA_MAX_FOV_DEG * DF_PANORAMA_PI / 180.0);
}

/* Resets self to face the centre of geometry at DF_PANORAMA_DEFAULT_FOV_DEG. */
static inline void df_panorama_view_reset(df_panorama_view* self, const df_panorama_geometry* geometry)
{
	df_panorama_view_look_at(self, df_panorama_center_longitude(geometry), df_panorama_center_latitude(geometry));
	df_panorama_view_set_fov(self, DF_PANORAMA_DEFAULT_FOV_DEG * DF_PANORAMA_PI / 180.0);
}

/* The next stop in or out. Returns false at the wide end, where there is no wider stop and the
   caller leaves the projection rather than pretending the step happened. */
bool df_panorama_view_step_fov(df_panorama_view* self, int32_t direction);

/* A drag turns the world under the pointer: crossing the viewport turns by one field of view,
   whatever the field of view is, so the gesture keeps the same feel at every stop. */
void df_panorama_view_drag(df_panorama_view* self, ld_pointf client_delta, ld_sizef viewport,
                           const df_panorama_view* from);

/* Positional traversal, for a held button: the viewport is a map of the whole file and the
   pointer picks the direction, which is zoom.md's inspect traversal applied to a sphere rather
   than to a rectangle. */
void df_panorama_view_aim(df_panorama_view* self, ld_pointf local, ld_sizef viewport,
                          const df_panorama_geometry* geometry);

/* The camera's own trigonometry, which cannot change while one frame is drawn. */
static inline df_panorama_camera_basis df_panorama_view_camera_basis(const df_panorama_view* self)
{
	df_panorama_camera_basis b;
	b.tan_half_fov = tan(self->fov / 2.0);
	b.sin_pitch = sin(self->pitch);
	b.cos_pitch = cos(self->pitch);
	b.sin_yaw = sin(self->yaw);
	b.cos_yaw = cos(self->yaw);
	return b;
}

/* The direction a viewport pixel looks along, as a unit vector, using precomputed camera basis.
   Writes *out_x, *out_y, *out_z. */
void df_panorama_view_direction_with_basis(double x, double y, ld_sizef viewport,
                                           const df_panorama_camera_basis* camera, double* out_x, double* out_y,
                                           double* out_z);

/* The direction a viewport pixel looks along, as a unit vector. Writes *out_x, *out_y, *out_z. */
void df_panorama_view_direction(const df_panorama_view* self, double x, double y, ld_sizef viewport, double* out_x,
                                double* out_y, double* out_z);

/* Which source texel a viewport pixel shows, or false where the file holds no sphere there.
   Writes *u and *v. */
bool df_panorama_view_texel_at(const df_panorama_view* self, double x, double y, ld_sizef viewport,
                               const df_panorama_geometry* geometry, double* u, double* v);

/* The patch of the file the current view covers, as a fraction of the file's own pixels on each
   axis, for the navigator to draw. */
ld_rectf df_panorama_view_covered_source_fraction(const df_panorama_view* self, ld_sizef viewport,
                                                  const df_panorama_geometry* geometry);

/* What a draw needs to know to project: whether it is projecting at all, which patch of the sphere
   the file holds, and where the camera is pointing. Passed by value, so nothing in the draw path
   reaches back into the state that produced it. */
typedef struct df_panorama_request
{
	bool active;
	df_panorama_geometry geometry;
	df_panorama_view view;
} df_panorama_request;

/* What a backend needs to draw the projection, derived in one place so a shader and the software
   rasteriser are never handed different cameras. */
draw_panorama_params df_panorama_shader_params(const df_panorama_geometry* geometry, const df_panorama_view* view,
                                               ld_sizef viewport);

/* View of source's pixels for panorama rendering; returns empty view if source is null. */
static inline dd_image_view df_panorama_pixels(const df_image* source)
{
	if (source == NULL)
	{
		dd_image_view empty;
		memset(&empty, 0, sizeof empty);
		return empty;
	}
	return df_image_view(source);
}

#ifdef __cplusplus
}
#endif

#endif
