// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The bubble the application's mark shows while the pointer rests on it: a table of how the application is
// running, short at first and complete once the pointer has stayed.

#ifndef DF_APP_INFO_BUBBLE_H
#define DF_APP_INFO_BUBBLE_H

#include "libdesktop/ui/window.h"

#include <stdbool.h>
#include <stdint.h>

typedef enum df_info_stage
{
	DF_INFO_NONE,
	DF_INFO_BRIEF,
	DF_INFO_FULL
} df_info_stage;

/* What the bubble shows once the pointer has rested on the mark for hovered_ms. */
df_info_stage df_info_stage_at(uint64_t hovered_ms);

/* The pointer came onto, or left, control id of anchor. Leaving closes the bubble. UI thread, as all of these. */
void df_info_bubble_hover(ui_view* anchor, uint32_t id, bool inside);

/* Opens, extends or refreshes the bubble as time passes: called from the mark's own timer. */
void df_info_bubble_tick(uint64_t now_ms);

/* Closes the bubble until the pointer next comes onto the mark. */
void df_info_bubble_close(void);

/* The bubble's view with the stage's rows filled in, for a test to lay out. */
ui_view* df_info_bubble_view_for_test(df_info_stage stage);

#endif
