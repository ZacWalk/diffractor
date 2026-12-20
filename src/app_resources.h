// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The application's embedded assets - the index database's schema and the world map - which
// app_resources.c reads from sys's embedded resource registry, and its mark drawn onto a surface.

#ifndef DF_APP_RESOURCES_H
#define DF_APP_RESOURCES_H

#include "df_base.h"

typedef enum df_app_resource
{
	DF_RESOURCE_SQL = 0,
	DF_RESOURCE_MAP_PNG,
	DF_RESOURCE_ICON_FONT
} df_app_resource;

/* Returns a view of the embedded resource bytes (static, valid for the process), or empty if not registered. */
dd_view_u8 df_load_app_resource(df_app_resource r);

dd_view_u8 df_resource_sql(void);
dd_view_u8 df_resource_map_png(void);
dd_view_u8 df_resource_icon_font(void);

/* Draws the application's mark centred on surface (BGRA8), transparent around it. */
void df_fill_app_logo(dd_image_slice surface);

#endif
