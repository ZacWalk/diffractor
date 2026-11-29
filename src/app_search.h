// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The address bar's completion strategy, built through a factory so its ranking and content
// rules can be driven from a test without a window. The address box's editing session - the committed
// address, the typed draft and whether a completion is being previewed - is libdesktop's
// ui::completion_session.

#pragma once

#include "libdesktop/ui/completion_box.h"

namespace ui
{
	class complete_strategy_t;
}

class view_state;

// The address bar's completion strategy. The concrete type stays in app_search.cpp.
std::shared_ptr<ui::complete_strategy_t> make_search_auto_complete(view_state& state,
                                                                   std::function<void(std::string)> set_text,
                                                                   std::function<void()> repaint = {});
