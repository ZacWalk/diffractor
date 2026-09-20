// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Pure GPS distance, DMS formatting, location distance detents, and map area radius calculations.

#include "model_location.h"

#include <stdio.h>

const double df_location_distance_detents_km[DF_LOCATION_DISTANCE_DETENT_COUNT] = {0.1, 0.25, 0.5,  1.0,  2.0,
                                                                                   5.0, 10.0, 25.0, 50.0, 100.0};

double df_gps_distance_km(df_gps a, df_gps other)
{
	static const double earth_radius_km = 6371.0;

	const double lat1r = df_deg2rad(a.latitude);
	const double lon1r = df_deg2rad(a.longitude);
	const double lat2r = df_deg2rad(other.latitude);
	const double lon2r = df_deg2rad(other.longitude);
	const double u = sin((lat2r - lat1r) / 2.0);
	const double v = sin((lon2r - lon1r) / 2.0);

	double h = u * u + cos(lat1r) * cos(lat2r) * v * v;
	if (h > 1.0)
	{
		h = 1.0;
	}
	return 2.0 * earth_radius_km * asin(sqrt(h));
}

dd_string df_gps_decimal_to_dms_str(double coord, bool is_ns, dd_slice_u8 out)
{
	LD_CHECK(out.p != NULL && out.len > 0);
	uint32_t n[3] = {0, 0, 0};
	df_gps_decimal_to_dms_arr(coord, n);
	const char dir = is_ns ? (coord < 0.0 ? 'S' : 'N') : (coord < 0.0 ? 'W' : 'E');
	char buf[64];
	const int len = snprintf(buf, sizeof buf, "%" PRIu32 ",%" PRIu32 ",%" PRIu32 "%c", n[0], n[1], n[2], dir);
	if (len <= 0)
	{
		out.p[0] = 0;
		return dd_string_make(out.p, 0);
	}
	return df_text_copy(out, dd_string_make((const uint8_t*)buf, (size_t)len));
}

double df_location_distance_at_detent(int32_t index)
{
	const int32_t clamped = df_clamp_i32(index, 0, DF_LOCATION_DISTANCE_DETENT_COUNT - 1);
	return df_location_distance_detents_km[clamped];
}

int32_t df_location_nearest_distance_detent(double km)
{
	for (int32_t i = 1; i < DF_LOCATION_DISTANCE_DETENT_COUNT; ++i)
	{
		const double lower = df_location_distance_detents_km[i - 1];
		const double upper = df_location_distance_detents_km[i];
		if (km <= upper)
		{
			return km * km < lower * upper ? i - 1 : i;
		}
	}
	return DF_LOCATION_DISTANCE_DETENT_COUNT - 1;
}

int32_t df_location_distance_detent_at_least(double km)
{
	for (int32_t i = 0; i < DF_LOCATION_DISTANCE_DETENT_COUNT; ++i)
	{
		if (km <= df_location_distance_detents_km[i])
		{
			return i;
		}
	}
	return DF_LOCATION_DISTANCE_DETENT_COUNT - 1;
}

double df_map_location_area_search_radius_km(const df_map_location_area* area)
{
	const df_gps centre = df_gps_is_valid(area->place_position) ? area->place_position : area->position;
	if (!df_gps_is_valid(centre))
	{
		return df_location_distance_at_detent(0);
	}

	const double corner_latitudes[2] = {area->min_latitude, area->max_latitude};
	const double corner_longitudes[2] = {area->min_longitude, area->max_longitude};
	double furthest = 0.0;

	for (size_t i = 0; i < 2; ++i)
	{
		for (size_t j = 0; j < 2; ++j)
		{
			const double d = df_gps_distance_km(centre, df_gps_make(corner_latitudes[i], corner_longitudes[j]));
			if (d > furthest)
			{
				furthest = d;
			}
		}
	}

	const double widest_detent = df_location_distance_detents_km[DF_LOCATION_DISTANCE_DETENT_COUNT - 1];
	if (furthest > widest_detent)
	{
		return furthest;
	}

	return df_location_distance_at_detent(df_location_distance_detent_at_least(furthest));
}

int32_t df_map_location_cell_span(int32_t visible_cells, int32_t rendered_width)
{
	if (visible_cells <= 0 || rendered_width <= 0)
	{
		return 16;
	}
	enum
	{
		TARGET_AREA_WIDTH = 12
	};
	const int32_t requested = df_max_i32(1, visible_cells * TARGET_AREA_WIDTH / rendered_width);
	uint32_t v = (uint32_t)requested;
	uint32_t floor_pow2 = 1;
	while (floor_pow2 <= v / 2u)
	{
		floor_pow2 <<= 1;
	}
	return (int32_t)floor_pow2;
}
