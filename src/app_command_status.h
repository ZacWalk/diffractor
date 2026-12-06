// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Progress dialog and status tracking for long-running operations. Displays progress,
// handles cancellation, and shows success/failure results for batch processing commands.

#pragma once
#include "ui_elements.h"
#include "ui_dialog.h"

struct folder_scan_item;

class command_status final
{
	enum class completion_type
	{
		none,
		show_errors,
		abort,
		complete
	};

	struct pending_publication
	{
		bool has_progress = false;
		std::string progress_message;
		int64_t progress_pos = 0;
		int64_t progress_total = 0;
		completion_type completion = completion_type::none;
		std::string completion_message;
	};

	// Thread-safe worker-facing status handed to background tasks as df::results_ptr. Holds no UI objects:
	// notifications reach command_status through its ui_scope guards, so a worker outlasting the status or
	// dialog never touches either and can drop the last reference on any thread.
	class status_channel final : public df::status_i
	{
	public:
		async_strategy& _async;
		// Raised by the dialog's Cancel and Close, which hold it themselves: the dialog can outlast the status.
		std::shared_ptr<std::atomic_int> _cancel_version = std::make_shared<std::atomic_int>(0);
		int _cancel_initial_value = 0;
		// The dialog closed cancelled - by Escape, or its window closed - as the UI thread last found it, for the
		// worker running the operation, which never reaches the dialog.
		mutable std::atomic_bool _dialog_cancelled = false;
		std::atomic<bool> _completed = false;
		mutable core::mutex _publication_mutex;

		_Guarded_by_(_publication_mutex) pending_publication _pending_publication;
		_Guarded_by_(_publication_mutex) bool _ui_callback_pending = false;
		int64_t _pos = 0;
		int64_t _total = 0;

		int64_t _processed_count = 0;
		int64_t _failed_count = 0;
		int64_t _ignore_count = 0;
		int64_t _canceled_count = 0;

		std::string _processed_first_name;
		std::string _failed_first_name;
		std::string _ignore_first_name;
		std::string _canceled_first_name;

		std::function<void()> _drain_ui;
		std::function<bool()> _is_dialog_canceled_ui;
		std::function<void(std::string_view)> _show_message_ui;
		std::function<void()> _wait_for_complete_ui;

		status_channel(async_strategy& as, const size_t total) : _async(as), _total(static_cast<int64_t>(total)) {}

		void attach(std::function<void()> drain_ui, std::function<bool()> is_dialog_canceled_ui,
		            std::function<void(std::string_view)> show_message_ui, std::function<void()> wait_for_complete_ui)
		{
			_drain_ui = std::move(drain_ui);
			_is_dialog_canceled_ui = std::move(is_dialog_canceled_ui);
			_show_message_ui = std::move(show_message_ui);
			_wait_for_complete_ui = std::move(wait_for_complete_ui);
		}

		void total(const size_t t)
		{
			core::exclusive_lock lock(_publication_mutex);
			_total = static_cast<int64_t>(t);
		}

		void show_message(const std::string_view message) override
		{
			if (_show_message_ui) _show_message_ui(message);
		}

		void message(const std::string_view message)
		{
			publish([this, message](pending_publication& pending)
			{
				pending.has_progress = true;
				pending.progress_message = message;
				pending.progress_pos = _pos;
				pending.progress_total = _total;
			});
		}

		void message(const std::string_view message, int64_t pos, int64_t total) override
		{
			publish([message, pos, total](pending_publication& pending)
			{
				pending.has_progress = true;
				pending.progress_message = message;
				pending.progress_pos = pos;
				pending.progress_total = total;
			});
		}

		bool is_canceled() const override
		{
			if (platform::is_ui_thread() && _is_dialog_canceled_ui && _is_dialog_canceled_ui()) return true;
			return _dialog_cancelled || _cancel_version->load() != _cancel_initial_value;
		}

		bool has_failures() const override
		{
			core::shared_lock lock(_publication_mutex);
			return _failed_count > 0;
		}

		void start_item(const std::string_view name) override
		{
			publish([this, name](pending_publication& pending)
			{
				pending.has_progress = true;
				pending.progress_message = name;
				pending.progress_pos = ++_pos;
				pending.progress_total = _total;
			});
		}

		void end_item(const std::string_view name, const item_status status) override
		{
			core::exclusive_lock lock(_publication_mutex);
			if (status == item_status::success)
			{
				if (_processed_first_name.empty()) _processed_first_name = name;
				++_processed_count;
			}
			else if (status == item_status::fail)
			{
				if (_failed_first_name.empty()) _failed_first_name = name;
				++_failed_count;
			}
			else if (status == item_status::ignore)
			{
				if (_ignore_first_name.empty()) _ignore_first_name = name;
				++_ignore_count;
			}
			else if (status == item_status::cancel)
			{
				if (_canceled_first_name.empty()) _canceled_first_name = name;
				++_canceled_count;
			}
		}

		void show_errors() override
		{
			publish([](pending_publication& pending) { pending.completion = completion_type::show_errors; });
		}

		void wait_for_complete() const override
		{
			if (_wait_for_complete_ui) _wait_for_complete_ui();
		}

		void abort(const std::string_view error_message) override
		{
			publish([error_message](pending_publication& pending)
			{
				pending.completion = completion_type::abort;
				pending.completion_message = error_message;
			});
		}

		void complete(const std::string_view message = {}) override
		{
			publish([message](pending_publication& pending)
			{
				pending.completion = completion_type::complete;
				pending.completion_message = message;
			});
		}

	private:
		template <typename T> void publish(T update)
		{
			auto queue_callback = false;
			{
				core::exclusive_lock lock(_publication_mutex);
				update(_pending_publication);
				if (!_ui_callback_pending)
				{
					_ui_callback_pending = true;
					queue_callback = true;
				}
			}

			if (queue_callback && _drain_ui)
			{
				_async.queue_ui(_drain_ui);
			}
		}
	};

	async_strategy& _async;
	// The dialog the status shows in, on the UI thread, while it lives: whoever made the status owns the dialog and
	// keeps it until wait_for_complete returns.
	std::function<dialog*()> _dlg;
	icon_index _icon;
	std::string _title;

	bool _closed = false;
	std::string _error_message;
	std::string _message;

	std::shared_ptr<status_channel> _channel;
	// Declared last so it ends first, disarming UI callbacks before any member is destroyed.
	platform::ui_scope _scope;

public:
	command_status(const command_status&) = delete;
	command_status& operator=(const command_status&) = delete;

	command_status(async_strategy& as, dialog& dlg, const icon_index& icon, const std::string_view title,
	               const size_t total, const std::string_view preparing = {}) :
		_async(as), _dlg(dlg._scope.guard([&dlg] { return &dlg; })), _icon(icon), _title(title),
		_channel(std::make_shared<status_channel>(as, total))
	{
		_channel->attach(_scope.guard([this] { drain_publication(); }),
		                 _scope.guard(
							 [this]
		{
			const auto* const d = _dlg();
			return d && d->is_canceled();
		}),
		                 _scope.guard([this](const std::string_view message) { show_message(message); }),
		                 _scope.guard([this] { wait_for_complete(); }));

		// A dialog whose window could not be made reads as cancelled from the start, as its window would.
		_channel->_dialog_cancelled = dlg.is_canceled();

		auto progress = std::make_unique<ui::progress_control>(dlg.frame(), preparing.empty() ? title : preparing);
		auto cancel = std::make_unique<ui::close_control>(dlg.frame(),
		                                                  [cancel_version = _channel->_cancel_version, &dlg]
		{
			++*cancel_version;
			dlg.frame().close(true);
		}, tt.button_cancel);

		std::vector<view_element_ptr> controls;
		controls.emplace_back(
			set_margin(std::make_unique<ui::title_control2>(dlg.frame(), icon, title, std::string{})));
		controls.emplace_back(std::make_unique<divider_element>());
		controls.emplace_back(std::move(progress));
		controls.emplace_back(std::move(cancel));
		dlg.show_controls(std::move(controls), {44}, {44});
	}

	~command_status()
	{
		if (!_channel->_completed)
		{
			_channel->_dialog_cancelled = true;
			_async.work_finished(this);
		}
	}

	df::results_ptr results() const { return _channel; }

	void total(const size_t t) { _channel->total(t); }

	void show_message(const std::string_view message)
	{
		auto* const dlg = _dlg();
		if (!_closed && dlg)
		{
			dlg->show_modal({
				set_margin(std::make_unique<ui::title_control2>(dlg->frame(), _icon, _title, message)),
				std::make_unique<divider_element>(),
				std::make_unique<ui::close_control>(dlg->frame()),
			});
		}
	}

	void message(const std::string_view message) { _channel->message(message); }
	void message(const std::string_view message, const int64_t pos, const int64_t total)
	{
		_channel->message(message, pos, total);
	}

	bool is_canceled() const { return _channel->is_canceled(); }
	bool has_failures() const { return _channel->has_failures(); }
	void start_item(const std::string_view name) { _channel->start_item(name); }
	void end_item(const std::string_view name, const item_status status) { _channel->end_item(name, status); }
	void show_errors() { _channel->show_errors(); }
	void abort(const std::string_view error_message) { _channel->abort(error_message); }
	void complete(const std::string_view message = {}) { _channel->complete(message); }

	void wait_for_complete() const
	{
		// Quitting ends every modal loop at once, and the completion comes back through the loop waited in here, so
		// a quit while the work runs would otherwise leave this waiting on it for ever.
		while (!_channel->_completed && !platform::is_closing())
		{
			auto* const dlg = _dlg();
			if (!dlg) break;
			dlg->wait_for_close();
			if (dlg->is_canceled()) _channel->_dialog_cancelled = true;
		}

		if (auto* const dlg = _dlg()) dlg->unlist_as_open();
	}

private:
	// The progress the dialog shows, while it shows the work's rather than its results.
	ui::progress_control* progress() const
	{
		auto* const dlg = _dlg();
		if (!dlg) return nullptr;

		for (const auto& c : dlg->_controls)
		{
			if (auto* const p = dynamic_cast<ui::progress_control*>(c.get())) return p;
		}

		return nullptr;
	}

	void drain_publication()
	{
		core::assert_true(platform::is_ui_thread());

		pending_publication pending;
		{
			core::exclusive_lock lock(_channel->_publication_mutex);
			pending = std::move(_channel->_pending_publication);
			_channel->_pending_publication = {};
			_channel->_ui_callback_pending = false;
		}

		if (!_closed && pending.has_progress)
		{
			if (auto* const p = progress())
			{
				p->message(pending.progress_message, pending.progress_pos, pending.progress_total);
				_async.work_progress(this, pending.progress_pos, pending.progress_total);
			}
		}

		if (pending.completion != completion_type::none)
		{
			_channel->_completed = true;
			_async.work_finished(this);
			if (pending.completion == completion_type::abort) _error_message = std::move(pending.completion_message);
			if (pending.completion == completion_type::complete) _message = std::move(pending.completion_message);
			show_results_or_close();
		}
	}

	std::string format_processed_message() const
	{
		int64_t total;
		int64_t processed_count;
		int64_t failed_count;
		int64_t ignore_count;
		int64_t canceled_count;
		std::string processed_first_name;
		std::string failed_first_name;
		std::string ignore_first_name;
		std::string canceled_first_name;
		{
			core::shared_lock lock(_channel->_publication_mutex);
			total = _channel->_total;
			processed_count = _channel->_processed_count;
			failed_count = _channel->_failed_count;
			ignore_count = _channel->_ignore_count;
			canceled_count = _channel->_canceled_count;
			processed_first_name = _channel->_processed_first_name;
			failed_first_name = _channel->_failed_first_name;
			ignore_first_name = _channel->_ignore_first_name;
			canceled_first_name = _channel->_canceled_first_name;
		}

		std::string result;
		const auto processed_status = total ? format_plural_text(tt.processed_x_of_x_fmt, processed_first_name,
		                                                         processed_count, core::file_size{}, total)
		                                    : format_plural_text(tt.processed_fmt, processed_first_name,
		                                                         processed_count, {}, total);

		if (const auto* const dlg = _dlg(); dlg && dlg->is_canceled())
		{
			result = core::replace_tokens(tt.cancel_was_pressed_after,
			                              [&](std::string& out, const std::string_view token)
			{
				if (token.empty()) out += processed_status;
			});
		}
		else
		{
			result = processed_status;
		}

		if (failed_count > 0)
		{
			result += " ";
			result += format_plural_text(tt.failed_items_fmt, failed_first_name, failed_count, {}, total);
		}

		if (ignore_count > 0)
		{
			result += " ";
			result += format_plural_text(tt.ignored_fmt, ignore_first_name, ignore_count, {}, total);
		}

		if (canceled_count > 0)
		{
			result += " ";
			result += format_plural_text(tt.canceled_items_fmt, canceled_first_name, canceled_count, {}, total);
		}

		return result;
	}

	void show_results_or_close()
	{
		core::assert_true(platform::is_ui_thread());
		bool has_item_failures;
		{
			core::shared_lock lock(_channel->_publication_mutex);
			has_item_failures = _channel->_failed_count > 0 || _channel->_canceled_count > 0;
		}

		auto* const dlg = _dlg();

		if (!_closed && dlg)
		{
			auto make_close = [this, dlg]
			{
				return std::make_unique<ui::close_control>(dlg->frame(),
				                                           [cancel_version = _channel->_cancel_version, dlg]
				{
					++*cancel_version;
					dlg->frame().close(true);
				}, tt.button_close);
			};

			// Progress is waited out, but results waiting on Close are something to answer, so from here the dialog
			// is among open_dialogs() for the agent tools (app_mcp_ui.cpp) until wait_for_complete is done with it.
			if (dlg->is_canceled() || has_item_failures || !_error_message.empty())
			{
				std::vector<view_element_ptr> controls;

				controls.emplace_back(set_margin(std::make_unique<ui::title_control>(_icon, _title)));
				controls.emplace_back(set_margin(std::make_unique<text_element>(format_processed_message())));

				if (!_message.empty())
				{
					controls.emplace_back(set_margin(std::make_unique<text_element>(_message)));
				}

				if (!_error_message.empty())
				{
					controls.emplace_back(set_margin(std::make_unique<text_element>(_error_message)));
				}

				controls.emplace_back(make_close());

				dlg->show_controls(std::move(controls), {44}, {44});
				dlg->list_as_open();
			}
			else if (!_message.empty())
			{
				dlg->show_controls(
					{
						set_margin(std::make_unique<ui::title_control2>(dlg->frame(), _icon, _title, _message)),
						std::make_unique<divider_element>(),
						make_close(),
					},
					{44}, {44});
				dlg->list_as_open();
			}
			else
			{
				dlg->close(false);
				_closed = true;
			}
		}
	}
};

inline item_status to_status(const platform::file_op_result_code code)
{
	switch (code)
	{
	case platform::file_op_result_code::ok: return item_status::success;
	case platform::file_op_result_code::cancelled: return item_status::cancel;
	case platform::file_op_result_code::failed: return item_status::fail;
	case platform::file_op_result_code::already_exists: return item_status::fail;
	default:;
	}

	return item_status::success;
}
