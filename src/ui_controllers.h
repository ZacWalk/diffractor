// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: UI input controllers for moving a selection and dragging its handles. A clickable
// element's controller is libdesktop UI's.

#pragma once

#include "libdesktop/ui.h"
#include "ui_view.h"

template <class TParent> class selection_move_controller final : public view_controller
{
public:
	TParent& _parent;
	rectd _device_start;
	quadd _existing_selection;
	bool _tracking = false;

	selection_move_controller(const view_host_ptr& host, TParent& parent, const recti bounds_in) :
		view_controller(host, bounds_in), _parent(parent)
	{
		_tracking = false;
	}

	~selection_move_controller() override
	{
		if (_tracking)
		{
			_tracking = false;
			_parent.selection(_existing_selection);
		}
	}

	platform::cursor cursor() const override
	{
		return _tracking ? platform::cursor::hand_up : platform::cursor::hand_down;
	}

	void on_pointer_down(const platform::pointer_event& e) override
	{
		if (e.button != platform::pointer_button::left) return;
		if (!_tracking)
		{
			_tracking = true;
			_last_loc = _start_loc = e.loc;
			_device_start = _parent.device_selection();
			_existing_selection = _parent.selection();
		}
	}

	void on_pointer_move(const platform::pointer_event& e) override
	{
		if (_tracking)
		{
			_last_loc = e.loc;
			update(true);
		}
	}

	void update(bool /*tracking*/) const
	{
		const auto offset = _start_loc - _last_loc;
		auto rr = _device_start.offset(-offset.x, -offset.y);
		_parent.device_selection(rr, false, true);
	}

	void on_pointer_up(const platform::pointer_event& e) override
	{
		if (e.button != platform::pointer_button::left) return;
		if (_tracking)
		{
			_tracking = false;
			_last_loc = e.loc;
			_parent._state.invalidate_view(view_invalid::controller);
			update(false);
		}
	}

	bool escape() override
	{
		if (!_tracking) return false;
		_tracking = false;
		_parent.selection(_existing_selection);
		return true;
	}
};

template <class TParent> class handle_move_controller final : public view_controller
{
public:
	TParent& _parent;
	rectd _device_start;
	quadd _existing_selection;
	bool _tracking;

	bool _left = false;
	bool _top = false;
	bool _right = false;
	bool _bottom = false;

	handle_move_controller(const view_host_ptr& host, TParent& parent, const rectd& start, const bool l, const bool t,
	                       const bool r, const bool b) : view_controller(host, start.round()), _parent(parent)
	{
		_left = l;
		_top = t;
		_right = r;
		_bottom = b;

		_tracking = false;
	}

	~handle_move_controller() override
	{
		if (_tracking)
		{
			_tracking = false;
			_parent.selection(_existing_selection);
		}
	}

	platform::cursor cursor() const override { return platform::cursor::move; }

	void on_pointer_down(const platform::pointer_event& e) override
	{
		if (e.button != platform::pointer_button::left) return;
		if (!_tracking)
		{
			_last_loc = _start_loc = e.loc;
			_device_start = _parent.device_selection();
			_existing_selection = _parent.selection();
			_tracking = true;
		}
	}

	void on_pointer_move(const platform::pointer_event& e) override
	{
		if (_tracking)
		{
			_last_loc = e.loc;
			update(true);
		}
	}

	void update(bool /*tracking*/) const
	{
		const auto offset = _start_loc - _last_loc;
		auto rr = _device_start.round();

		if (_left) rr.left = std::min(rr.left - offset.x, rr.right - 1);
		if (_top) rr.top = std::min(rr.top - offset.y, rr.bottom - 1);
		if (_right) rr.right = std::max(rr.right - offset.x, rr.left + 1);
		if (_bottom) rr.bottom = std::max(rr.bottom - offset.y, rr.top + 1);

		// 0 2
		// 3 2
		int active_point = 0;
		if (_top && _right) active_point = 1;
		if (_bottom && _right) active_point = 2;
		if (_bottom && _left) active_point = 3;

		_parent.device_selection2(rr, active_point);
	}

	void on_pointer_up(const platform::pointer_event& e) override
	{
		if (e.button != platform::pointer_button::left) return;
		if (_tracking)
		{
			_tracking = false;
			_last_loc = e.loc;
			update(false);
		}
	}

	bool escape() override
	{
		if (!_tracking) return false;
		_tracking = false;
		_parent.selection(_existing_selection);
		return true;
	}
};
