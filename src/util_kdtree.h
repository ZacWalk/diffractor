// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: KD-tree spatial index over caller-owned gazetteer points, with nearest-neighbor and
// rectangle queries - the closest named place to a GPS coordinate, or the markers inside a map's
// visible bounds.

#ifndef DF_UTIL_KDTREE_H
#define DF_UTIL_KDTREE_H

#include "df_base.h"

typedef struct df_kd_point
{
	float x;
	float y;
} df_kd_point;

typedef struct df_kd_payload
{
	uint32_t offset;
	uint32_t country;
	uint32_t id;
	float population;
} df_kd_payload;

typedef struct df_kd_coordinates
{
	float x;
	float y;
	uint32_t offset;
	uint32_t country;
	uint32_t id;
	float population;
} df_kd_coordinates;

typedef struct df_kd_points
{
	df_array points;   /* df_kd_point */
	df_array payloads; /* df_kd_payload */
} df_kd_points;

void df_kd_points_init(df_kd_points* p);
void df_kd_points_free(df_kd_points* p);
void df_kd_points_clear(df_kd_points* p);
dd_status df_kd_points_reserve(df_kd_points* p, size_t n);
dd_status df_kd_points_push(df_kd_points* p, float x, float y, uint32_t offset, uint32_t country, uint32_t id,
                            float population);
df_kd_coordinates df_kd_points_at(const df_kd_points* p, size_t i);

typedef struct df_kd_node
{
	float xmin;
	float ymin;
	float xmax;
	float ymax;
	uint32_t offset_or_child2;
	uint32_t count; /* 0 marks a branch */
} df_kd_node;

typedef struct df_kd_tree
{
	df_array nodes; /* df_kd_node */
} df_kd_tree;

void df_kd_tree_init(df_kd_tree* tree);
void df_kd_tree_free(df_kd_tree* tree);

/* Builds the tree over data, reordering data in place. Uses an explicit bounded stack (no recursion). */
dd_status df_kd_tree_build(df_kd_tree* tree, df_kd_points* data);

static inline bool df_kd_tree_is_empty(const df_kd_tree* tree)
{
	return tree->nodes.count == 0;
}

/* Finds the closest point to (x, y) with second-axis weight y_scale. Returns true and writes *out if found. */
bool df_kd_tree_find_closest(const df_kd_tree* tree, const df_kd_points* data, float x, float y, float y_scale,
                             df_kd_coordinates* out);

/* Appends every point within [xmin, xmax] x [ymin, ymax] to out (df_array of df_kd_coordinates). */
dd_status df_kd_tree_find_in_bounds(const df_kd_tree* tree, const df_kd_points* data, float xmin, float ymin,
                                    float xmax, float ymax, df_array* out);

#endif
