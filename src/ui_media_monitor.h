// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Per-view media-monitor geometry and pointer tracking shared by Items and Fullscreen.

#ifndef DF_UI_MEDIA_MONITOR_H
#define DF_UI_MEDIA_MONITOR_H

#include "ui_c64.h"
#include "ui_music.h"
#include "ui_sid.h"
#include "ui_tracker.h"
#include "view_items.h"

typedef struct df_media_monitor_state
{
	df_media_presentation_kind kind;
	const struct df_display_state* display;
	const void* source;
	uint64_t key;
	uint64_t c64_generation;
	size_t source_size;
	draw_textures* textures;
	bool laid_out;
	bool audio_pressed;
	double drawn_position;
	union
	{
		df_sid_monitor_state sid;
		df_tracker_monitor_state tracker;
		df_music_visualizer_state audio;
		df_c64_disk_state disk;
		df_c64_cartridge_state cartridge;
		df_c64_screen_state screen;
	} control;
} df_media_monitor_state;

void df_media_monitor_clear(df_media_monitor_state* monitor);
bool df_media_monitor_advanced(const df_media_monitor_state* monitor, const struct df_display_state* display);
void df_media_monitor_paint(df_media_monitor_state* monitor, df_media_presentation_kind kind, df_view_state* s,
                            ui_view* view, const ui_paint_event* paint, bool interactive);
uint32_t df_media_monitor_pointer(df_media_monitor_state* monitor, df_media_presentation_kind kind, df_view_state* s,
                                  ui_view* view, ui_canvas_state* canvas, uint32_t id, const ui_input* input);

#endif
