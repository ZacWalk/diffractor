// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The two things a media session asks of the application that hosts it - repaint, and run
// this on the UI thread. Kept apart from av_player.h so the application's strategies can implement
// it without compiling the player.

#pragma once

#include "ui_view.h"

#include <concepts>
#include <functional>
#include <type_traits>
#include <utility>

// Non-virtual compile-time handle for the two callbacks a media session asks of its host.
class av_host
{
public:
	template <typename Host>
		requires(!std::same_as<std::remove_cvref_t<Host>, av_host> &&
	             requires(Host& h, view_invalid invalid, std::function<void()> f) {
					 h.invalidate_view(invalid);
					 h.queue_ui(std::move(f));
				 })
	av_host(Host& host) noexcept : _object(&host), _ops(&ops_for<Host>())
	{
	}

	void invalidate_view(const view_invalid invalid) const { _ops->invalidate_view(_object, invalid); }
	void queue_ui(std::function<void()> f) const { _ops->queue_ui(_object, std::move(f)); }

private:
	struct ops
	{
		void (*invalidate_view)(void*, view_invalid);
		void (*queue_ui)(void*, std::function<void()>);
	};

	template <typename Host> static const ops& ops_for() noexcept
	{
		static constexpr ops table{
			[](void* p, const view_invalid invalid) { static_cast<Host*>(p)->invalidate_view(invalid); },
			[](void* p, std::function<void()> f) { static_cast<Host*>(p)->queue_ui(std::move(f)); },
		};
		return table;
	}

	void* _object = nullptr;
	const ops* _ops = nullptr;
};
