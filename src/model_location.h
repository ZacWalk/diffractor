// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: GPS coordinate and location structures. Defines df_gps for geographic
// positions, df_location for place information, df_attribution_cell for memoizing reverse
// geocoding, and distance calculations.

#ifndef DF_MODEL_LOCATION_H
#define DF_MODEL_LOCATION_H

#include "df_base.h"

#include <math.h>

#ifdef __cplusplus
extern "C"
{
#endif

struct df_location_cache;

enum
{
	DF_GPS_INVALID_COORDINATE = 180,
	/* Latitude has half the range of longitude, so it needs its own bound: 180 would accept a
	   latitude that cannot exist. */
	DF_GPS_MAX_VALID_LATITUDE = 90
};

typedef struct df_gps
{
	double latitude;
	double longitude;
} df_gps;

static inline bool df_gps_equiv(double a, double b)
{
	return fabs(a - b) < 0.00001;
}

static inline df_gps df_gps_make(double latitude, double longitude)
{
	df_gps g;
	g.latitude = latitude;
	g.longitude = longitude;
	return g;
}

static inline df_gps df_gps_empty(void)
{
	df_gps g;
	g.latitude = (double)DF_GPS_INVALID_COORDINATE;
	g.longitude = (double)DF_GPS_INVALID_COORDINATE;
	return g;
}

static inline bool df_gps_matches(df_gps a, df_gps b)
{
	return df_gps_equiv(a.latitude, b.latitude) && df_gps_equiv(a.longitude, b.longitude);
}

static inline bool df_gps_equal(df_gps a, df_gps b)
{
	return df_gps_matches(a, b);
}

static inline bool df_gps_is_empty(df_gps g)
{
	return df_gps_equiv(g.latitude, (double)DF_GPS_INVALID_COORDINATE) ||
	       df_gps_equiv(g.longitude, (double)DF_GPS_INVALID_COORDINATE);
}

static inline void df_gps_clear(df_gps* g)
{
	g->latitude = (double)DF_GPS_INVALID_COORDINATE;
	g->longitude = (double)DF_GPS_INVALID_COORDINATE;
}

/* Exact, not df_gps_equiv: used for ordered keys, where an epsilon comparison is not transitive. */
static inline int32_t df_gps_cmp(df_gps a, df_gps b)
{
	if (a.latitude != b.latitude)
	{
		return a.latitude < b.latitude ? -1 : 1;
	}
	if (a.longitude != b.longitude)
	{
		return a.longitude < b.longitude ? -1 : 1;
	}
	return 0;
}

static inline bool df_gps_is_valid(df_gps g)
{
	return fabs(g.latitude) <= (double)DF_GPS_MAX_VALID_LATITUDE &&
	       fabs(g.longitude) < (double)DF_GPS_INVALID_COORDINATE;
}

static inline double df_deg2rad(double deg)
{
	return deg * 3.14159265358979323846 / 180.0;
}

static inline double df_rad2deg(double rad)
{
	return rad * 180.0 / 3.14159265358979323846;
}

static inline double df_gps_magnitude_between(df_gps a, df_gps from_loc)
{
	const double d_lat = a.latitude - from_loc.latitude;
	const double d_lon = a.longitude - from_loc.longitude;
	return sqrt(d_lat * d_lat + d_lon * d_lon);
}

/* Haversine distance in kilometres between a and other. */
double df_gps_distance_km(df_gps a, df_gps other);

/* Formats coord as DMS into out (e.g. "51,30,12N") and returns a view of out. */
dd_string df_gps_decimal_to_dms_str(double coord, bool is_ns, dd_slice_u8 out);

/* Implemented in model_locations.c. */
dd_string df_gps_str(df_gps g, dd_slice_u8 out);
void df_gps_decimal_to_dms(double coord, uint32_t* deg, uint32_t* min, uint32_t* sec);
void df_gps_decimal_to_dms_arr(double coord, uint32_t u[3]);
double df_gps_dms_to_decimal(int32_t deg, int32_t min, int32_t sec);
double df_gps_dms_to_decimal_f(double deg, double min, double sec);

/* docs/locations.md#item-locations: the reverse-geocode memo key. Attribution answers at kilometre scale,
   so a cell of about 1 km (0.01 degrees) collapses nearby coordinates without changing the answer. */
typedef struct df_attribution_cell
{
	int32_t lat;
	int32_t lon;
} df_attribution_cell;

static const double DF_ATTRIBUTION_CELL_DEGREES = 0.01;

static inline df_attribution_cell df_attribution_cell_from_gps(df_gps c)
{
	df_attribution_cell cell;
	cell.lat = (int32_t)floor(c.latitude / DF_ATTRIBUTION_CELL_DEGREES);
	cell.lon = (int32_t)floor(c.longitude / DF_ATTRIBUTION_CELL_DEGREES);
	return cell;
}

static inline int32_t df_attribution_cell_cmp(df_attribution_cell l, df_attribution_cell r)
{
	if (l.lat != r.lat)
	{
		return l.lat < r.lat ? -1 : 1;
	}
	if (l.lon != r.lon)
	{
		return l.lon < r.lon ? -1 : 1;
	}
	return 0;
}

/* The place names contributed by coordinates to a free-text search. A scan and an index build use
   the same cell centre, rather than whichever picture in that cell happened to be visited first. */
typedef struct df_gps_search_names_result
{
	dd_string items[5]; /* interned strings */
} df_gps_search_names_result;

typedef struct df_gps_search_names
{
	df_array cells;         /* df_attribution_cell + df_gps_search_names_result entries */
	df_array place_parents; /* parent id entries */
} df_gps_search_names;

void df_gps_search_names_init(df_gps_search_names* self);
void df_gps_search_names_free(df_gps_search_names* self);
df_gps_search_names_result df_gps_search_names_at(df_gps_search_names* self, struct df_location_cache* locations,
                                                  df_gps coordinate);
uint32_t df_gps_search_names_parent_of(df_gps_search_names* self, struct df_location_cache* locations, dd_string place,
                                       dd_string state, dd_string country);

typedef struct df_location_and_distance
{
	df_gps position;
	double km;
} df_location_and_distance;

typedef struct df_selected_location
{
	uint32_t id;
	char search_text[DF_LINE_CAP];
	double latitude;
	double longitude;
} df_selected_location;

typedef struct df_split_location_result
{
	bool success;
	double x;
	double y;
	double z;
} df_split_location_result;

/* Implemented in model_locations.c. */
df_split_location_result df_split_location(dd_string text);

/* docs/locations.md#location-search: the distance slider's detents in kilometres. */
enum
{
	DF_LOCATION_DISTANCE_DETENT_COUNT = 10
};

extern const double df_location_distance_detents_km[DF_LOCATION_DISTANCE_DETENT_COUNT];
static const double DF_LOCATION_DEFAULT_SEARCH_KM = 10.0;

double df_location_distance_at_detent(int32_t index);
int32_t df_location_nearest_distance_detent(double km);
int32_t df_location_distance_detent_at_least(double km);

/* Implemented in model_locations.c. Writes into out and returns a view of it. */
dd_string df_format_distance_km(double km, dd_slice_u8 out);

/* docs/locations.md#place-data: the qualification level held in bits 0-1 of a gazetteer record's flags column. */
typedef enum df_location_qualification
{
	DF_LOCATION_QUAL_NAME = 0,
	DF_LOCATION_QUAL_NAME_COUNTRY = 1,
	DF_LOCATION_QUAL_NAME_REGION_COUNTRY = 2
} df_location_qualification;

enum
{
	DF_LOCATION_FLAG_LEVEL_MASK = 0x3u,
	DF_LOCATION_FLAG_EXTENT = 0x4u
};

typedef struct df_location
{
	uint32_t id;
	dd_string place;   /* interned */
	dd_string state;   /* interned */
	dd_string country; /* interned */
	df_gps position;
	double population;
	uint32_t flags;
} df_location;

static inline df_location df_location_empty(void)
{
	df_location loc;
	memset(&loc, 0, sizeof loc);
	loc.position = df_gps_empty();
	return loc;
}

static inline df_location_qualification df_location_qualification_of(const df_location* loc)
{
	const uint32_t level = loc->flags & DF_LOCATION_FLAG_LEVEL_MASK;
	return level >= 2u ? DF_LOCATION_QUAL_NAME_REGION_COUNTRY : (df_location_qualification)level;
}

static inline bool df_location_is_extent(const df_location* loc)
{
	return (loc->flags & DF_LOCATION_FLAG_EXTENT) != 0;
}

static inline uint32_t df_location_enclosing_city(const df_location* loc)
{
	return loc->flags >> 3;
}

static inline bool df_location_equal(const df_location* lhs, const df_location* rhs)
{
	return lhs->id == rhs->id;
}

static inline int32_t df_location_cmp(const df_location* lhs, const df_location* rhs)
{
	if (lhs->id != rhs->id)
	{
		return lhs->id < rhs->id ? -1 : 1;
	}
	return 0;
}

static inline bool df_location_is_empty(const df_location* loc)
{
	return loc->id == 0 && loc->place.len == 0 && loc->state.len == 0 && loc->country.len == 0 &&
	       df_gps_is_empty(loc->position);
}

static inline bool df_location_has_gps(const df_location* loc)
{
	return !df_gps_is_empty(loc->position);
}

/* Implemented in model_locations.c. */
dd_string df_location_str(const df_location* loc, dd_slice_u8 out);
void df_location_clear(df_location* loc);
dd_string df_qualified_name(const df_location* loc, dd_slice_u8 out);

/* docs/locations.md#item-locations: how a coordinate was attributed. */
typedef enum df_location_attribution
{
	DF_LOCATION_ATTR_NONE = 0,
	DF_LOCATION_ATTR_AT,
	DF_LOCATION_ATTR_NEAR,
	DF_LOCATION_ATTR_REMOTE
} df_location_attribution;

/* docs/locations.md#item-locations: eight points, not sixteen. */
typedef enum df_location_bearing
{
	DF_LOCATION_BEARING_NORTH = 0,
	DF_LOCATION_BEARING_NORTH_EAST,
	DF_LOCATION_BEARING_EAST,
	DF_LOCATION_BEARING_SOUTH_EAST,
	DF_LOCATION_BEARING_SOUTH,
	DF_LOCATION_BEARING_SOUTH_WEST,
	DF_LOCATION_BEARING_WEST,
	DF_LOCATION_BEARING_NORTH_WEST
} df_location_bearing;

static inline df_location_bearing df_location_bearing_from_degrees(double degrees)
{
	while (degrees < 0.0)
	{
		degrees += 360.0;
	}
	while (degrees >= 360.0)
	{
		degrees -= 360.0;
	}
	return (df_location_bearing)(((int32_t)((degrees + 22.5) / 45.0)) % 8);
}

/* Initial great-circle bearing from `from` towards `to`, in degrees clockwise from north. Implemented in
   model_locations.c. */
double df_location_bearing_degrees(df_gps from, df_gps to);

typedef struct df_located_place
{
	df_location place;
	df_location_attribution attribution;
	double distance_km;
	df_location nearest;
	double nearest_km;
	df_location_bearing nearest_bearing;
} df_located_place;

static inline bool df_located_place_is_located(const df_located_place* lp)
{
	return lp->attribution != DF_LOCATION_ATTR_NONE;
}

/* Implemented in model_locations.c. */
dd_string df_bearing_descriptor(const df_located_place* lp, dd_slice_u8 out);
dd_string df_attributed_name(const df_located_place* lp, dd_slice_u8 out);

static inline double df_location_attribution_radius_km(double population)
{
	if (population >= 1000000.0) return 100.0;
	if (population >= 100000.0) return 50.0;
	if (population >= 10000.0) return 25.0;
	if (population >= 1000.0) return 15.0;
	return 10.0;
}

/* A place is Near within three attribution radii, so this is the widest any place can reach. */
static const double DF_LOCATION_MAX_ATTRIBUTION_KM = 300.0;

typedef struct df_map_location_area
{
	char name[DF_NAME_CAP];
	dd_string state;   /* interned */
	dd_string country; /* interned */
	uint32_t count;
	ld_point cell;
	int32_t cell_span;
	df_gps position;
	double min_latitude;
	double min_longitude;
	double max_latitude;
	double max_longitude;
	double population;
	df_gps place_position;
} df_map_location_area;

double df_map_location_area_search_radius_km(const df_map_location_area* area);

static inline bool df_map_location_area_contains(const df_map_location_area* area, ld_point map_cell)
{
	return map_cell.x >= area->cell.x && map_cell.x < area->cell.x + area->cell_span && map_cell.y >= area->cell.y &&
	       map_cell.y < area->cell.y + area->cell_span;
}

static inline bool df_map_location_area_has_same_photo_bounds(const df_map_location_area* a,
                                                              const df_map_location_area* b)
{
	return df_gps_equal(a->position, b->position) && df_gps_equiv(a->min_latitude, b->min_latitude) &&
	       df_gps_equiv(a->min_longitude, b->min_longitude) && df_gps_equiv(a->max_latitude, b->max_latitude) &&
	       df_gps_equiv(a->max_longitude, b->max_longitude);
}

int32_t df_map_location_cell_span(int32_t visible_cells, int32_t rendered_width);

#ifdef __cplusplus
}
#endif

#endif
