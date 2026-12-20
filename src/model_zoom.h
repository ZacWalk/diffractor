// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Pure image zoom scale, source-space center, anchoring, bounds geometry,
// and navigator visibility timing.

#ifndef DF_MODEL_ZOOM_H
#define DF_MODEL_ZOOM_H

#include "df_base.h"

#ifdef __cplusplus
extern "C"
{
#endif

typedef enum df_zoom_scale_mode
{
	DF_ZOOM_SCALE_FIT = 0,
	DF_ZOOM_SCALE_FIT_WIDTH,
	DF_ZOOM_SCALE_FILL,
	DF_ZOOM_SCALE_EXPLICIT
} df_zoom_scale_mode;

typedef enum df_zoom_pane
{
	DF_ZOOM_PANE_PRIMARY = 0,
	DF_ZOOM_PANE_SECONDARY
} df_zoom_pane;

typedef struct df_zoom_geometry
{
	df_rectd destination;
	df_pointd center;
} df_zoom_geometry;

enum
{
	DF_ZOOM_SCALE_LADDER_COUNT = 19,
	DF_ZOOM_NAVIGATOR_DIP = 160,
	DF_ZOOM_NAVIGATOR_SURFACE_EXTENT = 512
};

extern const double df_zoom_scale_ladder[DF_ZOOM_SCALE_LADDER_COUNT];

typedef struct df_zoom_view_state
{
	df_zoom_scale_mode mode;
	double scale;
	df_pointd center;
	df_pointd last_explicit_center;
	df_zoom_scale_mode restore_mode;
	ld_sizef source;
	bool carried_fit;
	bool has_explicit;
} df_zoom_view_state;

void df_zoom_view_state_init(df_zoom_view_state* self);

static inline df_zoom_scale_mode df_zoom_view_state_mode(const df_zoom_view_state* self)
{
	return self->mode;
}

static inline bool df_zoom_view_state_is_fit(const df_zoom_view_state* self)
{
	return self->mode == DF_ZOOM_SCALE_FIT;
}

static inline bool df_zoom_view_state_is_carried_fit(const df_zoom_view_state* self)
{
	return self->carried_fit;
}

static inline double df_zoom_view_state_explicit_scale(const df_zoom_view_state* self)
{
	return self->scale;
}

static inline df_pointd df_zoom_view_state_center(const df_zoom_view_state* self)
{
	return self->center;
}

double df_zoom_fit_scale(ld_sizef source, ld_sizef viewport, bool enlarge);
double df_zoom_fit_variant_scale(df_zoom_scale_mode mode, ld_sizef source, ld_sizef viewport, bool enlarge);
ld_pointf df_zoom_accelerate_pan(ld_pointf delta, double ramp);
df_pointd df_zoom_auto_pan_velocity(df_pointd offset, double dead_zone, double max_speed);
ld_pointf df_zoom_navigator_center(ld_pointf location, ld_sizef extent);
ld_pointf df_zoom_look_around_center(ld_pointf local, ld_sizef source, ld_sizef viewport, double scale);

double df_zoom_view_state_effective_scale(const df_zoom_view_state* self, double fit);
bool df_zoom_view_state_is_magnified(const df_zoom_view_state* self, double fit);
void df_zoom_view_state_update_source(df_zoom_view_state* self, ld_sizef source, double fit);
void df_zoom_view_state_update_fit_variant(df_zoom_view_state* self, ld_sizef source, ld_sizef viewport, bool enlarge);
void df_zoom_view_state_fit(df_zoom_view_state* self);
void df_zoom_view_state_fit_width(df_zoom_view_state* self, ld_sizef source, ld_sizef viewport);
void df_zoom_view_state_fill(df_zoom_view_state* self, ld_sizef source, ld_sizef viewport);
void df_zoom_view_state_set_explicit(df_zoom_view_state* self, double scale, df_pointd center);
void df_zoom_view_state_set_center(df_zoom_view_state* self, df_pointd center);
void df_zoom_view_state_set_anchored(df_zoom_view_state* self, double scale, double old_scale, ld_sizef source,
                                     ld_sizef viewport, ld_pointf anchor);
ld_pointf df_zoom_view_state_source_point_at(const df_zoom_view_state* self, ld_sizef source, ld_sizef viewport,
                                             double fit, ld_pointf anchor);
void df_zoom_view_state_center_source_point_at(df_zoom_view_state* self, ld_pointf source_point, ld_sizef source,
                                               ld_sizef viewport, double fit, ld_pointf anchor);
void df_zoom_view_state_toggle_fit(df_zoom_view_state* self);
void df_zoom_view_state_pan_source(df_zoom_view_state* self, ld_pointf delta, ld_sizef source, ld_sizef viewport,
                                   double fit);
void df_zoom_view_state_zoom_region(df_zoom_view_state* self, ld_rectf region, ld_sizef source, ld_sizef viewport,
                                    double fit);
void df_zoom_view_state_step(df_zoom_view_state* self, int32_t direction, double fit, ld_sizef source,
                             ld_sizef viewport, ld_pointf anchor);
df_zoom_geometry df_zoom_view_state_geometry(const df_zoom_view_state* self, ld_sizef source, ld_sizef viewport,
                                             double fit);

ld_rectf df_client_rect_to_source(ld_rectf client, ld_rectf image_bounds, ld_sizef source);
ld_rectf df_source_rect_to_client(ld_rectf source_rect, ld_rectf image_bounds, ld_sizef source);
ld_rectf df_offset_source_rect(ld_rectf source_rect, ld_pointf delta, ld_sizef source);
ld_rectf df_fit_preserving_aspect(ld_rectf destination, ld_sizef source);

typedef struct df_comparison_zoom_state
{
	df_zoom_view_state primary;
	df_zoom_view_state secondary;
	df_zoom_pane active;
} df_comparison_zoom_state;

void df_comparison_zoom_state_init(df_comparison_zoom_state* self);

static inline df_zoom_pane df_comparison_zoom_other(df_zoom_pane pane)
{
	return pane == DF_ZOOM_PANE_PRIMARY ? DF_ZOOM_PANE_SECONDARY : DF_ZOOM_PANE_PRIMARY;
}

void df_comparison_zoom_set_active(df_comparison_zoom_state* self, df_zoom_pane pane);

static inline df_zoom_view_state* df_comparison_zoom_state_of(df_comparison_zoom_state* self, df_zoom_pane pane)
{
	return pane == DF_ZOOM_PANE_PRIMARY ? &self->primary : &self->secondary;
}

static inline df_zoom_view_state* df_comparison_zoom_active_state(df_comparison_zoom_state* self)
{
	return df_comparison_zoom_state_of(self, self->active);
}

static inline void df_comparison_zoom_sync_inactive(df_comparison_zoom_state* self)
{
	*df_comparison_zoom_state_of(self, df_comparison_zoom_other(self->active)) = *df_comparison_zoom_active_state(self);
}

#ifdef __cplusplus
}
#endif

#endif
