// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The geometry of looking around inside an equirectangular panorama - the camera the user
// turns, the field-of-view ladder that replaces the zoom ladder while projected, and where a
// direction lands in the file's pixels.

#include "ui_panorama.h"

const double df_panorama_fov_ladder_deg[DF_PANORAMA_FOV_LADDER_COUNT] = {120.0, 100.0, 85.0, 70.0, 60.0, 50.0, 40.0,
                                                                         32.0,  25.0,  20.0, 15.0, 12.0, 9.0};

bool df_panorama_texel_at(const df_panorama_geometry* g, double longitude, double latitude, double* u, double* v)
{
	const double left = df_panorama_longitude_at_left(g);

	while (longitude < left)
	{
		longitude += 2.0 * DF_PANORAMA_PI;
	}
	while (longitude >= left + 2.0 * DF_PANORAMA_PI)
	{
		longitude -= 2.0 * DF_PANORAMA_PI;
	}

	const double uu = (longitude - left) * (double)g->full_width / (2.0 * DF_PANORAMA_PI);
	const double vv = (df_panorama_latitude_at_top(g) - latitude) * (double)g->full_height / DF_PANORAMA_PI;

	*u = uu;
	*v = vv;

	return uu >= 0.0 && uu < (double)g->cropped_width && vv >= 0.0 && vv < (double)g->cropped_height;
}

bool df_panorama_view_step_fov(df_panorama_view* self, int32_t direction)
{
	if (direction == 0)
	{
		return true;
	}

	const double current = df_panorama_view_fov_degrees(self);

	/* The ladder descends, so stepping in takes the first stop below the current one and stepping
	   out walks it backwards to take the first stop above. */
	if (direction > 0)
	{
		for (size_t i = 0; i < DF_PANORAMA_FOV_LADDER_COUNT; ++i)
		{
			const double stop = df_panorama_fov_ladder_deg[i];
			if (stop < current - 0.01)
			{
				df_panorama_view_set_fov(self, stop * DF_PANORAMA_PI / 180.0);
				return true;
			}
		}

		return true; /* Already at the narrowest stop: held there rather than stepped past. */
	}

	for (size_t i = DF_PANORAMA_FOV_LADDER_COUNT; i-- > 0;)
	{
		if (df_panorama_fov_ladder_deg[i] > current + 0.01)
		{
			df_panorama_view_set_fov(self, df_panorama_fov_ladder_deg[i] * DF_PANORAMA_PI / 180.0);
			return true;
		}
	}

	return false;
}

void df_panorama_view_drag(df_panorama_view* self, ld_pointf client_delta, ld_sizef viewport,
                           const df_panorama_view* from)
{
	if (viewport.width <= 0.0f || viewport.height <= 0.0f)
	{
		return;
	}

	const double radians_per_pixel = from->fov / (double)viewport.width;
	self->fov = from->fov;
	df_panorama_view_look_at(self, from->yaw - (double)client_delta.x * radians_per_pixel,
	                         from->pitch + (double)client_delta.y * radians_per_pixel);
}

void df_panorama_view_aim(df_panorama_view* self, ld_pointf local, ld_sizef viewport,
                          const df_panorama_geometry* geometry)
{
	if (viewport.width <= 0.0f || viewport.height <= 0.0f)
	{
		return;
	}

	const double x = df_clamp_f64((double)local.x / (double)viewport.width, 0.0, 1.0);
	const double y = df_clamp_f64((double)local.y / (double)viewport.height, 0.0, 1.0);

	df_panorama_view_look_at(self, df_panorama_longitude_at_left(geometry) + x * df_panorama_longitude_span(geometry),
	                         df_panorama_latitude_at_top(geometry) - y * df_panorama_latitude_span(geometry));
}

void df_panorama_view_direction_with_basis(double x, double y, ld_sizef viewport,
                                           const df_panorama_camera_basis* camera, double* out_x, double* out_y,
                                           double* out_z)
{
	const double half = (double)viewport.width / 2.0;
	const double cam_x = (x - half) / half * camera->tan_half_fov;
	const double cam_y = -(y - (double)viewport.height / 2.0) / half * camera->tan_half_fov;

	/* Pitch about X first, then yaw about Y: rolling the horizon is not something a viewer may
	   do to a picture the stitcher levelled. */
	const double pitched_y = cam_y * camera->cos_pitch + camera->sin_pitch;
	const double pitched_z = -cam_y * camera->sin_pitch + camera->cos_pitch;

	const double wx = cam_x * camera->cos_yaw + pitched_z * camera->sin_yaw;
	const double wy = pitched_y;
	const double wz = -cam_x * camera->sin_yaw + pitched_z * camera->cos_yaw;

	const double length = sqrt(wx * wx + wy * wy + wz * wz);
	const double scale = length > 1e-12 ? 1.0 / length : 0.0;

	*out_x = wx * scale;
	*out_y = wy * scale;
	*out_z = wz * scale;
}

void df_panorama_view_direction(const df_panorama_view* self, double x, double y, ld_sizef viewport, double* out_x,
                                double* out_y, double* out_z)
{
	const df_panorama_camera_basis basis = df_panorama_view_camera_basis(self);
	df_panorama_view_direction_with_basis(x, y, viewport, &basis, out_x, out_y, out_z);
}

bool df_panorama_view_texel_at(const df_panorama_view* self, double x, double y, ld_sizef viewport,
                               const df_panorama_geometry* geometry, double* u, double* v)
{
	double dx = 0.0;
	double dy = 0.0;
	double dz = 0.0;
	df_panorama_view_direction(self, x, y, viewport, &dx, &dy, &dz);

	return df_panorama_texel_at(geometry, atan2(dx, dz), asin(df_clamp_f64(dy, -1.0, 1.0)), u, v);
}

ld_rectf df_panorama_view_covered_source_fraction(const df_panorama_view* self, ld_sizef viewport,
                                                  const df_panorama_geometry* geometry)
{
	/* The vertical field follows from the horizontal one through the tangent, not linearly: the
	   camera is a pinhole, so a box computed as fov * height / width is short of what is really on
	   screen, by a quarter at the widest stop. */
	const double vw = (double)viewport.width > 1.0 ? (double)viewport.width : 1.0;
	const double vertical_fov = 2.0 * atan(tan(self->fov / 2.0) * (double)viewport.height / vw);
	const double lon_span_raw = df_panorama_longitude_span(geometry);
	const double longitude_span = lon_span_raw > 1e-9 ? lon_span_raw : 1e-9;
	const double lat_span_raw = df_panorama_latitude_span(geometry);
	const double latitude_span = lat_span_raw > 1e-9 ? lat_span_raw : 1e-9;

	const double center_x = (remainder(self->yaw - df_panorama_center_longitude(geometry), 2.0 * DF_PANORAMA_PI) +
	                         longitude_span / 2.0) /
	                        longitude_span;
	const double top = df_clamp_f64(self->pitch + vertical_fov / 2.0, -DF_PANORAMA_PI / 2.0, DF_PANORAMA_PI / 2.0);
	const double bottom = df_clamp_f64(self->pitch - vertical_fov / 2.0, -DF_PANORAMA_PI / 2.0, DF_PANORAMA_PI / 2.0);
	const double top_y = (df_panorama_latitude_at_top(geometry) - top) / latitude_span;
	const double bottom_y = (df_panorama_latitude_at_top(geometry) - bottom) / latitude_span;

	const double width = self->fov / longitude_span;

	ld_rectf r;
	r.x = (float)(center_x - width / 2.0);
	r.y = (float)top_y;
	r.width = (float)width;
	r.height = (float)(bottom_y - top_y);
	return r;
}

draw_panorama_params df_panorama_shader_params(const df_panorama_geometry* geometry, const df_panorama_view* view,
                                               ld_sizef viewport)
{
	draw_panorama_params result;
	memset(&result, 0, sizeof result);

	result.yaw = (float)view->yaw;
	result.pitch = (float)view->pitch;
	result.tan_half_fov = (float)tan(view->fov / 2.0);
	const double vh = (double)viewport.height > 1.0 ? (double)viewport.height : 1.0;
	result.aspect = (float)((double)viewport.width / vh);

	result.longitude_left = (float)df_panorama_longitude_at_left(geometry);
	/* A file that closes the circle covers all of it. Scaling by its declared crop instead would
	   leave the pixel or two a writer rounded away uncovered, and the join - the one place the
	   tolerance exists to make seamless - would show a hairline of background. */
	result.u_scale = df_panorama_wraps_longitude(geometry)
	                     ? 1.0f
	                     : (float)((double)geometry->full_width /
	                               (double)(geometry->cropped_width > 1 ? geometry->cropped_width : 1));
	result.latitude_top = (float)df_panorama_latitude_at_top(geometry);
	result.v_scale = (float)((double)geometry->full_height /
	                         (double)(geometry->cropped_height > 1 ? geometry->cropped_height : 1));

	result.wraps = df_panorama_wraps_longitude(geometry);

	return result;
}
