// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Iterative KD-tree build and spatial queries with fixed-depth explicit stacks.

#include "util_kdtree.h"

#include <float.h>
#include <math.h>

_Static_assert(sizeof(df_kd_node) == 24, "kd-tree nodes are sized to pack the gazetteer tightly");

enum
{
	DF_KD_MAX_POINTS_PER_NODE = 16,
	DF_KD_STACK_CAP = 128
};

static inline float kd_dist(float x1, float y1, float x2, float y2, float y_scale)
{
	const float dx = x1 - x2;
	const float dy = (y1 - y2) * y_scale;
	return dx * dx + dy * dy;
}

static inline float kd_dist_to_box(float x, float y, const df_kd_node* node, float y_scale)
{
	const float dx = x < node->xmin ? node->xmin - x : (x > node->xmax ? x - node->xmax : 0.0f);
	const float dy = (y < node->ymin ? node->ymin - y : (y > node->ymax ? y - node->ymax : 0.0f)) * y_scale;
	return dx * dx + dy * dy;
}

static inline bool kd_equiv(float a, float b)
{
	return fabsf(a - b) <= 1e-6f;
}

void df_kd_points_init(df_kd_points* p)
{
	LD_CHECK(p != NULL);
	df_array_init(&p->points, sizeof(df_kd_point));
	df_array_init(&p->payloads, sizeof(df_kd_payload));
}

void df_kd_points_free(df_kd_points* p)
{
	LD_CHECK(p != NULL);
	df_array_free(&p->points);
	df_array_free(&p->payloads);
}

void df_kd_points_clear(df_kd_points* p)
{
	LD_CHECK(p != NULL);
	df_array_clear(&p->points);
	df_array_clear(&p->payloads);
}

dd_status df_kd_points_reserve(df_kd_points* p, size_t n)
{
	LD_CHECK(p != NULL);
	const dd_status st = df_array_reserve(&p->points, n);
	if (st != DD_OK)
	{
		return st;
	}
	return df_array_reserve(&p->payloads, n);
}

dd_status df_kd_points_push(df_kd_points* p, float x, float y, uint32_t offset, uint32_t country, uint32_t id,
                            float population)
{
	LD_CHECK(p != NULL);
	df_kd_point* pt = (df_kd_point*)df_array_push(&p->points);
	if (pt == NULL)
	{
		return DD_NO_MEMORY;
	}
	df_kd_payload* pl = (df_kd_payload*)df_array_push(&p->payloads);
	if (pl == NULL)
	{
		df_array_remove(&p->points, p->points.count - 1u);
		return DD_NO_MEMORY;
	}
	pt->x = x;
	pt->y = y;
	pl->offset = offset;
	pl->country = country;
	pl->id = id;
	pl->population = population;
	return DD_OK;
}

df_kd_coordinates df_kd_points_at(const df_kd_points* p, size_t i)
{
	const df_kd_point* pt = (const df_kd_point*)df_array_at(&p->points, i);
	const df_kd_payload* pl = (const df_kd_payload*)df_array_at(&p->payloads, i);
	df_kd_coordinates c = {pt->x, pt->y, pl->offset, pl->country, pl->id, pl->population};
	return c;
}

static void kd_points_swap(df_kd_points* p, size_t a, size_t b)
{
	df_kd_point* pts = (df_kd_point*)p->points.p;
	df_kd_payload* pls = (df_kd_payload*)p->payloads.p;

	const df_kd_point tmp_pt = pts[a];
	pts[a] = pts[b];
	pts[b] = tmp_pt;

	const df_kd_payload tmp_pl = pls[a];
	pls[a] = pls[b];
	pls[b] = tmp_pl;
}

void df_kd_tree_init(df_kd_tree* tree)
{
	LD_CHECK(tree != NULL);
	df_array_init(&tree->nodes, sizeof(df_kd_node));
}

void df_kd_tree_free(df_kd_tree* tree)
{
	LD_CHECK(tree != NULL);
	df_array_free(&tree->nodes);
}

typedef struct kd_build_frame
{
	size_t offset;
	size_t n;
	uint32_t parent_index;
	bool is_child2;
} kd_build_frame;

dd_status df_kd_tree_build(df_kd_tree* tree, df_kd_points* data)
{
	LD_CHECK(tree != NULL);
	LD_CHECK(data != NULL);

	df_array_clear(&tree->nodes);
	if (data->points.count == 0)
	{
		return DD_OK;
	}

	const dd_status res_st = df_array_reserve(&tree->nodes, data->points.count / (DF_KD_MAX_POINTS_PER_NODE / 2u) + 2u);
	if (res_st != DD_OK)
	{
		return res_st;
	}

	kd_build_frame stack[DF_KD_STACK_CAP];
	size_t sp = 0;
	stack[sp++] = (kd_build_frame){0, data->points.count, 0, false};

	while (sp > 0)
	{
		const kd_build_frame frame = stack[--sp];
		const size_t offset = frame.offset;
		const size_t n = frame.n;

		const uint32_t index = (uint32_t)tree->nodes.count;
		df_kd_node* node = (df_kd_node*)df_array_push(&tree->nodes);
		if (node == NULL)
		{
			return DD_NO_MEMORY;
		}

		if (frame.is_child2)
		{
			df_kd_node* parent = (df_kd_node*)df_array_at(&tree->nodes, frame.parent_index);
			parent->offset_or_child2 = index;
		}

		const df_kd_point* pts = (const df_kd_point*)data->points.p;
		float xmin = pts[offset].x;
		float xmax = xmin;
		float ymin = pts[offset].y;
		float ymax = ymin;

		for (size_t i = 1; i < n; i++)
		{
			const df_kd_point c = pts[offset + i];
			if (c.x < xmin)
			{
				xmin = c.x;
			}
			if (c.x > xmax)
			{
				xmax = c.x;
			}
			if (c.y < ymin)
			{
				ymin = c.y;
			}
			if (c.y > ymax)
			{
				ymax = c.y;
			}
		}

		node->xmin = xmin;
		node->ymin = ymin;
		node->xmax = xmax;
		node->ymax = ymax;

		if (n <= DF_KD_MAX_POINTS_PER_NODE || sp + 2u > DF_KD_STACK_CAP)
		{
			node->offset_or_child2 = (uint32_t)offset;
			node->count = (uint32_t)n;
			continue;
		}

		const float dx = xmax - xmin;
		const float dy = ymax - ymin;
		const int split_axis = dx > dy ? 0 : 1;

		size_t left = offset;
		size_t right = offset + n - 1u;

		if (split_axis == 0)
		{
			const float split_val = 0.5f * (xmin + xmax);
			for (;;)
			{
				while (pts[left].x < split_val)
				{
					left++;
				}
				while (pts[right].x > split_val)
				{
					right--;
				}
				if (right < left)
				{
					break;
				}
				if (kd_equiv(pts[left].x, pts[right].x))
				{
					left += (right - left) / 2u;
					break;
				}
				kd_points_swap(data, left, right);
				left++;
				right--;
			}
		}
		else
		{
			const float split_val = 0.5f * (ymin + ymax);
			for (;;)
			{
				while (pts[left].y < split_val)
				{
					left++;
				}
				while (pts[right].y > split_val)
				{
					right--;
				}
				if (right < left)
				{
					break;
				}
				if (kd_equiv(pts[left].y, pts[right].y))
				{
					left += (right - left) / 2u;
					break;
				}
				kd_points_swap(data, left, right);
				left++;
				right--;
			}
		}

		if (left == offset || left == offset + n)
		{
			left = offset + n / 2u;
		}

		/* Push child2 first so child1 is popped immediately and placed at index + 1. */
		stack[sp++] = (kd_build_frame){left, n - (left - offset), index, true};
		stack[sp++] = (kd_build_frame){offset, left - offset, index, false};
	}

	return DD_OK;
}

typedef struct kd_search_frame
{
	uint32_t index;
	float box_d2;
} kd_search_frame;

bool df_kd_tree_find_closest(const df_kd_tree* tree, const df_kd_points* data, float x, float y, float y_scale,
                             df_kd_coordinates* out)
{
	LD_CHECK(tree != NULL);
	LD_CHECK(data != NULL);
	LD_CHECK(out != NULL);

	if (tree->nodes.count == 0)
	{
		memset(out, 0, sizeof *out);
		return false;
	}

	const df_kd_node* nodes = (const df_kd_node*)tree->nodes.p;
	const df_kd_point* pts = (const df_kd_point*)data->points.p;

	float closest_d2 = FLT_MAX;
	size_t closest = SIZE_MAX;

	kd_search_frame stack[DF_KD_STACK_CAP];
	size_t sp = 0;
	stack[sp++] = (kd_search_frame){0u, 0.0f};

	while (sp > 0)
	{
		const kd_search_frame frame = stack[--sp];
		if (frame.box_d2 >= closest_d2)
		{
			continue;
		}

		const df_kd_node* node = &nodes[frame.index];
		if (node->count != 0)
		{
			for (uint32_t i = 0; i < node->count; i++)
			{
				const size_t pt_idx = (size_t)node->offset_or_child2 + i;
				const float d2 = kd_dist(pts[pt_idx].x, pts[pt_idx].y, x, y, y_scale);
				if (d2 < closest_d2)
				{
					closest_d2 = d2;
					closest = pt_idx;
				}
			}
			continue;
		}

		const uint32_t child1 = frame.index + 1u;
		const uint32_t child2 = node->offset_or_child2;
		const float d1 = kd_dist_to_box(x, y, &nodes[child1], y_scale);
		const float d2 = kd_dist_to_box(x, y, &nodes[child2], y_scale);

		if (d1 <= d2)
		{
			if (d2 < closest_d2 && sp < DF_KD_STACK_CAP)
			{
				stack[sp++] = (kd_search_frame){child2, d2};
			}
			if (d1 < closest_d2 && sp < DF_KD_STACK_CAP)
			{
				stack[sp++] = (kd_search_frame){child1, d1};
			}
		}
		else
		{
			if (d1 < closest_d2 && sp < DF_KD_STACK_CAP)
			{
				stack[sp++] = (kd_search_frame){child1, d1};
			}
			if (d2 < closest_d2 && sp < DF_KD_STACK_CAP)
			{
				stack[sp++] = (kd_search_frame){child2, d2};
			}
		}
	}

	if (closest == SIZE_MAX)
	{
		memset(out, 0, sizeof *out);
		return false;
	}

	*out = df_kd_points_at(data, closest);
	return true;
}

dd_status df_kd_tree_find_in_bounds(const df_kd_tree* tree, const df_kd_points* data, float xmin, float ymin,
                                    float xmax, float ymax, df_array* out)
{
	LD_CHECK(tree != NULL);
	LD_CHECK(data != NULL);
	LD_CHECK(out != NULL);
	LD_CHECK(out->stride == sizeof(df_kd_coordinates));

	if (tree->nodes.count == 0)
	{
		return DD_OK;
	}

	const df_kd_node* nodes = (const df_kd_node*)tree->nodes.p;
	const df_kd_point* pts = (const df_kd_point*)data->points.p;

	uint32_t stack[DF_KD_STACK_CAP];
	size_t sp = 0;
	stack[sp++] = 0u;

	while (sp > 0)
	{
		const uint32_t index = stack[--sp];
		const df_kd_node* node = &nodes[index];

		if (node->xmin > xmax || node->xmax < xmin || node->ymin > ymax || node->ymax < ymin)
		{
			continue;
		}

		if (node->count != 0)
		{
			for (uint32_t i = 0; i < node->count; i++)
			{
				const size_t pt_idx = (size_t)node->offset_or_child2 + i;
				const df_kd_point c = pts[pt_idx];
				if (c.x >= xmin && c.x <= xmax && c.y >= ymin && c.y <= ymax)
				{
					df_kd_coordinates* dst = (df_kd_coordinates*)df_array_push(out);
					if (dst == NULL)
					{
						return DD_NO_MEMORY;
					}
					*dst = df_kd_points_at(data, pt_idx);
				}
			}
			continue;
		}

		if (sp + 2u <= DF_KD_STACK_CAP)
		{
			stack[sp++] = node->offset_or_child2;
			stack[sp++] = index + 1u;
		}
	}

	return DD_OK;
}
