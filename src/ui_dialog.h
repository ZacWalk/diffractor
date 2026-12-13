// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Dialog management and layout. Provides dialog construction helpers,
// standard dialog layouts, and modal dialog handling.

#pragma once

#include <utility>

#include "libdesktop/ui.h"
#include "libdesktop/ui/compose.h"
#include "libdesktop/ui/slider_row.h"
#include "libdesktop/ui/table_element.h"
#include "ui_elements.h"
#include "files.h"
#include "app_text.h"
#include "util_spell.h"

namespace ui
{
	std::vector<recti> layout_collage(recti draw_bounds, const std::vector<sizei>& dimensions);

	class auto_complete_match : public view_element
	{
	public:
		int weight = 0;
		// How many items choosing this finds, when that could be said cheaply; drawn beside it.
		std::optional<uint64_t> count;
		// Drawn from the collection's own words, tags and places, so a count of none means it leads
		// nowhere and it is not offered.
		bool drop_when_empty = false;

		auto_complete_match() noexcept = default;

		explicit auto_complete_match(const view_element_options& style_in) noexcept : view_element(style_in) {}

		~auto_complete_match() override = default;
		virtual std::string edit_text() const = 0;
	};

	using auto_complete_match_ptr = std::unique_ptr<auto_complete_match>;
	using auto_complete_results = std::vector<auto_complete_match_ptr>;
	using match_highlights = std::vector<core::part_t>;

	class complete_strategy_t
	{
	public:
		virtual ~complete_strategy_t() = default;
		bool resize_to_show_results = false;
		bool auto_select_first = true;
		bool folder_select_button = false;
		uint32_t max_predictions = 20u;
		// How many results a search control's list is tall enough for, every one whole; 0 for sixteen lines.
		uint32_t rows_shown = 0;

		enum class select_type
		{
			click,
			double_click,
			arrow,
			init
		};

		virtual std::string no_results_message() = 0;
		virtual void selected(auto_complete_match* i, select_type st) = 0;
		virtual auto_complete_match* selected() const = 0;
		virtual void search(const std::string& query, std::function<void(auto_complete_results)> complete) = 0;
		virtual void initialise(std::function<void(auto_complete_results)> complete) = 0;

		// Drop any cached vocabulary and selection. Not every strategy holds either.
		virtual void clear() {}
	};

	using complete_strategy_ptr = std::unique_ptr<complete_strategy_t>;

	// A dialog row that reserves column 1 for a label and gives the rest to its control.
	class labelled_element : public view_element
	{
	protected:
		std::string _label;

		labelled_element() noexcept = default;

		explicit labelled_element(const std::string_view label) : _label(label) {}

		recti control_bounds(const render::measure_context& mc, const recti row) const
		{
			auto r = row;
			if (!core::is_empty(_label)) r.left += mc.col_widths.c1;
			return r;
		}

	public:
		void label(const std::string_view label) { _label = label; }
		// What the row is called, for the agent tools that fill a dialog's fields by name.
		const std::string& label() const { return _label; }

		sizei measure(render::measure_context& mc, const int cx) const override
		{
			if (!core::is_empty(_label))
			{
				const auto label_extent = mc.measure_text(_label, render::font_face::dialog,
				                                          render::text_style::single_line, cx);
				mc.col_widths.c1 = std::max(mc.col_widths.c1, label_extent.cx + mc.padding2);
			}

			return {cx, default_control_height(mc)};
		}

		void render(render::draw_context& dc, const pointi element_offset) const override
		{
			if (!core::is_empty(_label))
			{
				auto r = bounds.offset(element_offset);
				r.right = r.left + dc.col_widths.c1 - dc.padding2;
				dc.draw_text(_label, r, render::font_face::dialog, render::text_style::single_line,
				             core::color(dc.colors.foreground, dc.colors.alpha), {});
			}

			render_children(dc, element_offset);
		}
	};

	// A labelled row whose control area is a single edit box.
	class labelled_edit_element : public labelled_element
	{
	protected:
		edit_ptr _edit;

		using labelled_element::labelled_element;

		// Splits the control area between the edit and a trailing toolbar button.
		void layout_edit_and_toolbar(render::measure_context& mc, const toolbar_ptr& tb) const
		{
			auto edit_bounds = control_bounds(mc, bounds);
			auto tb_bounds = bounds;
			const auto tb_extent = tb->measure_toolbar(mc, 50);
			const auto split = edit_bounds.right - tb_extent.cx - mc.padding2;
			tb_bounds.left = split + mc.padding2 / 2;
			tb_bounds.top += (tb_bounds.height() - tb_extent.cy) / 2;
			edit_bounds.right = split;

			_edit->layout(mc, edit_bounds);
			tb->layout(mc, tb_bounds);
		}

	public:
		void focus() const
		{
			if (_edit) _edit->focus();
		}

		void visit_children(core::function_ref<void(view_element&)> visit) const override
		{
			if (_edit) visit(*_edit);
		}

		void layout(render::measure_context& mc, const recti bounds_in) override
		{
			bounds = bounds_in;
			_edit->layout(mc, control_bounds(mc, bounds));
		}
	};

	class edit_control final : public labelled_edit_element
	{
		std::string& _val;

	public:
		edit_control(frame& /*h*/, const std::string_view label, std::string& v,
		             const std::function<void(std::string_view)>& changed = {},
		             std::function<word_completions(std::string_view, size_t)> complete_word = {},
		             std::string cue = {}) : labelled_edit_element(label), _val(v)
		{
			edit_styles edit_style;
			edit_style.complete_word = std::move(complete_word);
			edit_style.cue = std::move(cue);
			_edit = ui::text_input(v, [this, changed](const std::string_view text)
			{
				_val = text;
				if (changed) changed(text);
			}, edit_style);
		}

		edit_control(frame& /*h*/, std::string& v) : _val(v)
		{
			edit_styles edit_style;
			_edit = ui::text_input(v, [this](const std::string_view text) { _val = text; }, edit_style);
		}

		edit_control(frame& /*h*/, std::string& v, const std::vector<std::string>& auto_completes) : _val(v)
		{
			edit_styles edit_style;
			edit_style.auto_complete_list = auto_completes;
			_edit = ui::text_input(v, [this](const std::string_view text) { _val = text; }, edit_style);
		}

		edit_control(frame& /*h*/, const std::string_view label, std::string& v,
		             const std::vector<std::string>& auto_completes) : labelled_edit_element(label), _val(v)
		{
			edit_styles edit_style;
			edit_style.auto_complete_list = auto_completes;
			_edit = ui::text_input(v, [this](const std::string_view text) { _val = text; }, edit_style);
		}

		void dispatch_event(const view_element_event& event) override
		{
			if (event.type == view_element_event_type::populate)
			{
				_edit->text(_val);
			}
		}

		void auto_completes(const std::vector<std::string>& texts) const { _edit->auto_completes(texts); }
	};

	class edit_picker_control final : public labelled_edit_element
	{
		std::string& _val;
		toolbar_ptr _tb;

		std::vector<std::string> _auto_completes;
		// The frame the menu opens over, by id: a panel's frame is often a local of the function that builds the panel.
		frame_id _parent = 0;
		std::function<void(std::string_view)> _changed;
		// The menu's commands are shared, and can outlast the control.
		platform::ui_scope _scope;

	public:
		edit_picker_control(frame& parent, std::string& v, std::vector<std::string> auto_completes,
		                    std::function<void(std::string_view)> changed = {}, std::string cue = {}) :
			_val(v), _auto_completes(std::move(auto_completes)), _parent(parent.id()), _changed(std::move(changed))
		{
			edit_styles edit_style;
			edit_style.cue = std::move(cue);
			_edit = ui::text_input(v, [this](const std::string_view text) { changed_to(text); }, edit_style);

			const auto c = std::make_shared<command>();
			c->icon = icon_index::add;
			c->invoke = _scope.guard([this] { show_menu(); });

			toolbar_styles styles;
			_tb = ui::make_toolbar(styles, {c});
		}

		edit_picker_control(frame& parent, const std::string_view label, std::string& v,
		                    std::vector<std::string> auto_completes) :
			labelled_edit_element(label), _val(v), _auto_completes(std::move(auto_completes)), _parent(parent.id())
		{
			edit_styles edit_style;
			_edit = ui::text_input(v, [this](const std::string_view text) { changed_to(text); }, edit_style);
		}

		void changed_to(const std::string_view text) const
		{
			_val = text;
			if (_changed) _changed(text);
		}

		void visit_children(core::function_ref<void(view_element&)> visit) const override
		{
			if (_edit) visit(*_edit);
			if (_tb) visit(*_tb);
		}

		void dispatch_event(const view_element_event& event) override
		{
			if (event.type == view_element_event_type::populate)
			{
				_edit->text(_val);
			}
		}

		void layout(render::measure_context& mc, const recti bounds_in) override
		{
			bounds = bounds_in;
			layout_edit_and_toolbar(mc, _tb);
		}

		void show_menu() const
		{
			std::vector<command_ptr> commands;

			for (const auto& s : _auto_completes)
			{
				auto c = std::make_shared<command>();
				c->text = s;
				c->invoke = _scope.guard([this, s]
				{
					_edit->text(s);
					changed_to(s);
				});

				commands.emplace_back(c);
			}

			if (auto* const parent = find_frame(_parent)) parent->track_menu(_tb->window_bounds(), commands);
			if (auto* const parent = find_frame(_parent)) parent->invalidate();
		}
	};

	class password_control final : public labelled_edit_element
	{
		std::string& _val;

	public:
		password_control(frame& /*h*/, const std::string_view label, std::string& v) :
			labelled_edit_element(label), _val(v)
		{
			edit_styles edit_style;
			edit_style.password = true;
			_edit = ui::text_input(v, [this](const std::string_view text) { _val = text; }, edit_style);
		}

		password_control(frame& /*h*/, std::string& v) : _val(v)
		{
			edit_styles edit_style;
			edit_style.password = true;
			_edit = ui::text_input(v, [this](const std::string_view text) { _val = text; }, edit_style);
		}

		void dispatch_event(const view_element_event& event) override
		{
			if (event.type == view_element_event_type::populate)
			{
				_edit->text(_val);
			}
		}
	};

	class multi_line_edit_control final : public view_element
	{
		std::string& _text;
		edit_ptr _edit;
		const int _edit_height;
		std::function<void(std::string_view)> _changed;

	public:
		// Text that is not prose - a search, a folder - is not spell checked.
		multi_line_edit_control(frame& /*h*/, std::string& v, const int height = 6, const bool wants_return = false,
		                        std::function<void(std::string_view)> changed = {}, const bool spelling = true,
		                        std::function<word_completions(std::string_view, size_t)> complete_word = {},
		                        std::string cue = {}) : _text(v), _edit_height(height), _changed(std::move(changed))
		{
			edit_styles edit_style;
			edit_style.multi_line = true;
			edit_style.want_return = wants_return;
			if (spelling) edit_style.spelling = &spell_dictionary();
			edit_style.complete_word = std::move(complete_word);
			edit_style.cue = std::move(cue);
			_edit = ui::text_input(v, [this](const std::string_view text)
			{
				_text = text;
				if (_changed) _changed(text);
			}, edit_style);
		}

		void focus() const { _edit->focus(); }

		void text(const std::string_view text) const
		{
			_text = text;
			_edit->text(text);
		}

		void dispatch_event(const view_element_event& event) override
		{
			if (event.type == view_element_event_type::populate)
			{
				// Text already showing is left as it is: putting it back would throw the caret to the end
				// while its owner repopulates the panel under someone typing.
				if (_edit->text() != _text) _edit->text(_text);
			}
		}

		void visit_children(core::function_ref<void(view_element&)> visit) const override
		{
			if (_edit) visit(*_edit);
		}

		sizei measure(render::measure_context& mc, const int cx) const override
		{
			return {cx, _edit_height * mc.text_line_height(render::font_face::dialog)};
		}

		void layout(render::measure_context& mc, const recti bounds_in) override
		{
			bounds = bounds_in;
			auto rEdit = bounds;
			_edit->layout(mc, rEdit);
		}
	};

	class recommended_words_control final : public view_element
	{
		toolbar_ptr _tb;
		const std::function<void(std::string_view)> _f;
		// The refresh it adds to its group can outlast it, in a group other controls share.
		platform::ui_scope _scope;

	public:
		using refresh_group = std::shared_ptr<std::vector<std::function<void()>>>;

		recommended_words_control(frame& /*h*/, const std::vector<std::string_view>& words,
		                          const std::function<void(std::string_view)>& f,
		                          const std::function<bool(std::string_view)>& is_checked = {},
		                          refresh_group shared_refresh = {})
		{
			toolbar_styles styles;
			styles.wrap = true;
			std::vector<command_ptr> commands;
			const auto refresh = shared_refresh ? std::move(shared_refresh)
			                                    : std::make_shared<refresh_group::element_type>();
			std::vector<std::pair<std::string_view, std::weak_ptr<command>>> command_states;

			for (auto word : words)
			{
				const auto c = std::make_shared<command>();
				c->text = word;
				c->toolbar_text = word;
				c->checkable = static_cast<bool>(is_checked);
				c->checked = is_checked && is_checked(word);
				c->invoke = [f, is_checked, word, refresh]
				{
					f(word);
					if (is_checked)
					{
						for (const auto& update : *refresh) update();
					}
				};
				command_states.emplace_back(word, c);
				commands.emplace_back(c);
			}

			_tb = ui::make_toolbar(styles, commands);
			auto* const tb = _tb.get();
			refresh->emplace_back(_scope.guard([is_checked, command_states = std::move(command_states), tb]
			{
				for (const auto& [word, weak_command] : command_states)
				{
					if (const auto command = weak_command.lock()) command->checked = is_checked && is_checked(word);
				}
				if (tb) tb->update_button_state(false, false);
			}));
			refresh->back()();
		}

		void visit_children(core::function_ref<void(view_element&)> visit) const override
		{
			if (_tb) visit(*_tb);
		}

		sizei measure(render::measure_context& mc, const int cx) const override
		{
			auto cy = 0;

			if (_tb)
			{
				const auto toolbar_extent = _tb->measure_toolbar(mc, cx);
				cy += toolbar_extent.cy;
			}

			return {cx, cy};
		}

		void layout(render::measure_context& mc, const recti bounds_in) override
		{
			bounds = bounds_in;

			if (_tb)
			{
				_tb->layout(mc, bounds);
			}
		}
	};

	class num_control final : public labelled_edit_element
	{
		int& _val;
		bool _empty_zero = false;
		std::function<void(int)> _changed;

	public:
		num_control(frame& /*h*/, const std::string_view label, int& v, const bool empty_zero = false,
		            std::function<void(int)> changed = {}) :
			labelled_edit_element(label), _val(v), _empty_zero(empty_zero), _changed(std::move(changed))
		{
			edit_styles edit_style;
			edit_style.number = true;
			_edit = ui::text_input(empty_zero && v == 0 ? std::string{} : core::to_string(v),
			                       [this](const std::string_view text)
			{
				_val = core::to_int(text);
				if (_changed) _changed(_val);
			}, edit_style);
		}

		void dispatch_event(const view_element_event& event) override
		{
			if (event.type == view_element_event_type::populate)
			{
				_edit->text(_empty_zero && _val == 0 ? std::string{} : core::to_string(_val));
			}
		}
	};

	class float_control final : public labelled_edit_element
	{
		double& _val;

	public:
		float_control(frame& /*h*/, const std::string_view label, double& v) : labelled_edit_element(label), _val(v)
		{
			edit_styles edit_style;
			edit_style.number = true;
			_edit = ui::text_input(core::to_string(v, 5),
			                       [this](const std::string_view text) { _val = core::to_double(text); }, edit_style);
		}

		float_control(frame& /*h*/, double& v) : _val(v)
		{
			edit_styles edit_style;
			edit_style.number = true;
			_edit = ui::text_input(core::to_string(v, 5),
			                       [this](const std::string_view text) { _val = core::to_double(text); }, edit_style);
		}

		void dispatch_event(const view_element_event& event) override
		{
			if (event.type == view_element_event_type::populate)
			{
				_edit->text(core::to_string(_val, 5));
			}
		}
	};

	// Two numbers, the second "of" the first - an episode of a season's, a track of an album's. A second of zero is
	// unknown, so it shows empty.
	class num_pair_control final : public labelled_element
	{
		core::xy8& _val;
		edit_ptr _edit1;
		edit_ptr _edit2;
		mutable recti _of_bounds;
		std::function<void()> _changed;

		static std::string second_text(const int value) { return value == 0 ? std::string{} : core::to_string(value); }

	public:
		num_pair_control(frame& /*h*/, const std::string_view label, core::xy8& v, std::function<void()> changed = {}) :
			labelled_element(label), _val(v), _changed(std::move(changed))
		{
			edit_styles edit_style;
			edit_style.number = true;
			_edit1 = ui::text_input(core::to_string(_val.x), [this](const std::string_view text)
			{
				_val.x = static_cast<int16_t>(core::to_int(text));
				if (_changed) _changed();
			}, edit_style);
			_edit2 = ui::text_input(second_text(_val.y), [this](const std::string_view text)
			{
				_val.y = static_cast<int16_t>(core::to_int(text));
				if (_changed) _changed();
			}, edit_style);
		}

		void visit_children(core::function_ref<void(view_element&)> visit) const override
		{
			if (_edit1) visit(*_edit1);
			if (_edit2) visit(*_edit2);
		}

		void dispatch_event(const view_element_event& event) override
		{
			if (event.type == view_element_event_type::populate)
			{
				_edit1->text(core::to_string(_val.x));
				_edit2->text(second_text(_val.y));
			}
		}

		void render(render::draw_context& dc, const pointi element_offset) const override
		{
			// The word between the two boxes is what makes them a pair, so it shows with or without a label.
			dc.draw_text(tt.num_of, _of_bounds.offset(element_offset), render::font_face::dialog,
			             render::text_style::single_line, core::color(dc.colors.foreground, dc.colors.alpha), {});

			labelled_element::render(dc, element_offset);
		}

		void layout(render::measure_context& mc, const recti bounds_in) override
		{
			bounds = bounds_in;
			const auto controls_left = bounds.left + (core::is_empty(_label) ? 0 : mc.col_widths.c1);
			const auto of_extent = mc.measure_text(tt.num_of, render::font_face::dialog,
			                                       render::text_style::single_line, bounds.width());
			const auto desired_edit_width = core::round(60 * mc.scale_factor);
			const auto available_width = std::max(0, bounds.right - controls_left - of_extent.cx - mc.padding2 * 2);
			const auto edit_width = std::min(desired_edit_width, available_width / 2);

			const recti edit1_bounds{controls_left, bounds.top, controls_left + edit_width, bounds.bottom};
			_of_bounds = {edit1_bounds.right + mc.padding2, bounds.top, edit1_bounds.right + mc.padding2 + of_extent.cx,
			              bounds.bottom};
			const recti edit2_bounds{_of_bounds.right + mc.padding2, bounds.top,
			                         _of_bounds.right + mc.padding2 + edit_width, bounds.bottom};

			_edit1->layout(mc, edit1_bounds);
			_edit2->layout(mc, edit2_bounds);
		}
	};

	class folder_picker_control final : public view_element
	{
		std::string& _text;
		edit_ptr _edit;
		toolbar_ptr _tb;
		// The frame laid out again as the list grows, by id: a panel's frame is often a local of the function that
		// builds the panel.
		frame_id _parent = 0;
		bool _multiline = false;
		mutable int _edit_height = 0;
		// The lines a list of folders was last measured to show.
		mutable int _lines_shown = 0;
		std::function<void(std::string_view)> _changed;

		// A list of folders is as tall as every line it holds and one more to type on, so dozens are read and edited
		// without scrolling inside it: the page around it scrolls instead.
		static int lines_to_show(const std::string_view text)
		{
			constexpr auto fewest_lines = 10;
			const auto lines = static_cast<int>(std::ranges::count(text, '\n')) + 1;
			return std::max(fewest_lines, lines + 1);
		}

		// Lays the panel out again once the list holds more or fewer lines than it was measured to show.
		void fit_lines() const
		{
			if (!_multiline || _lines_shown == 0 || lines_to_show(_text) == _lines_shown) return;
			if (auto* const parent = find_frame(_parent)) parent->layout();
		}

	public:
		folder_picker_control(frame& h, std::string& path, const bool multiline = false,
		                      std::function<void(std::string_view)> changed = {}) :
			_text(path), _parent(h.id()), _multiline(multiline), _changed(std::move(changed))
		{
			edit_styles edit_style;
			edit_style.file_system_auto_complete = !_multiline;
			edit_style.multi_line = _multiline;
			edit_style.want_return = _multiline;
			_edit = ui::text_input(path, [this](const std::string_view text)
			{
				_text = text;
				if (_changed) _changed(text);
				fit_lines();
			}, edit_style);

			const auto c = std::make_shared<command>();
			c->icon = icon_index::folder;
			c->text = _multiline ? tt.add_folder.sv() : std::string_view{};
			if (_multiline) c->toolbar_text = c->text;
			// A command is shared - a menu or a bubble can hold it - so it reaches the control only while it lives.
			c->invoke = _scope.guard([this] { browse_for_folder(); });

			toolbar_styles styles;
			_tb = ui::make_toolbar(styles, {c});
		}

		void visit_children(core::function_ref<void(view_element&)> visit) const override
		{
			if (_edit) visit(*_edit);
			if (_tb) visit(*_tb);
		}

		sizei measure(render::measure_context& mc, const int cx) const override
		{
			if (_multiline)
			{
				_lines_shown = lines_to_show(_text);
				_edit_height = default_control_height(mc, _lines_shown);
				const auto tb_extent = _tb->measure_toolbar(mc, 50);
				return {cx, _edit_height + tb_extent.cy + mc.padding2};
			}

			_edit_height = default_control_height(mc, 1);
			return {cx, _edit_height};
		}

		void layout(render::measure_context& mc, const recti bounds_in) override
		{
			bounds = bounds_in;

			auto edit_bounds = bounds;
			auto tb_bounds = edit_bounds;

			if (_multiline)
			{
				edit_bounds.bottom = edit_bounds.top + _edit_height;

				const auto tb_extent = _tb->measure_toolbar(mc, 50);
				tb_bounds.left = tb_bounds.right - tb_extent.cx;
				tb_bounds.top = tb_bounds.bottom - tb_extent.cy;
			}
			else
			{
				const auto tb_extent = _tb->measure_toolbar(mc, 50);
				const auto split = edit_bounds.right - tb_extent.cx - mc.padding2;
				tb_bounds.left = split + mc.padding2 / 2;
				tb_bounds.top += (tb_bounds.height() - tb_extent.cy) / 2;
				edit_bounds.right = split;
			}

			_edit->layout(mc, edit_bounds);
			_tb->layout(mc, tb_bounds);
		}

		void browse_for_folder() const
		{
			auto existing_last_path = std::string(_text);

			if (_multiline)
			{
				const auto lines = core::split(existing_last_path, true,
				                               [](const char c) { return c == '\n' || c == '\r'; });

				if (!lines.empty())
				{
					existing_last_path = lines.back();
				}
			}

			const auto is_exclude = core::is_exclude(existing_last_path);
			auto browse_path = core::folder_path(
				core::trim(is_exclude ? existing_last_path.substr(1) : existing_last_path));

			if (platform::browse_for_folder(browse_path))
			{
				if (_multiline)
				{
					const auto text = std::string(browse_path.text());
					const auto original_len = static_cast<int>(_edit->text().size());
					if (!_text.empty()) _text += "\n";
					_text += text;
					_edit->text(_text);
					_edit->select(original_len, -1);
				}
				else
				{
					auto text = std::string(browse_path.text());
					if (is_exclude) text.insert(text.begin(), '-');
					_text = text;
					_edit->text(_text);
					_edit->select_all();
				}

				if (_changed) _changed(_text);
				fit_lines();
				_edit->focus();
			}
		}

	private:
		platform::ui_scope _scope;
	};

	class select_control final : public labelled_element
	{
		std::string& _text;
		toolbar_ptr _tb;

		mutable recti _label_bounds;
		mutable recti _text_bounds;

		// The frame the menu opens over, by id: a panel's frame is often a local of the function that builds the panel.
		frame_id _parent = 0;
		std::function<std::vector<command_ptr>(select_control*)> _commands;

	public:
		// The button's icon says what its menu does: add to the value, or choose it.
		select_control(frame& h, const std::string_view label, std::string& text,
		               std::function<std::vector<command_ptr>(select_control*)> commands,
		               const icon_index icon = icon_index::add) :
			labelled_element(label), _text(text), _parent(h.id()), _commands(std::move(commands))
		{
			const auto c = std::make_shared<command>();
			c->icon = icon;
			// A command is shared - a menu or a bubble can hold it - so it reaches the control only while it lives.
			c->invoke = _scope.guard([this] { show_menu(); });

			toolbar_styles styles;
			_tb = ui::make_toolbar(styles, {c});
		}

		void visit_children(core::function_ref<void(view_element&)> visit) const override
		{
			if (_tb) visit(*_tb);
		}

		void layout(render::measure_context& mc, const recti bounds_in) override
		{
			bounds = bounds_in;

			const auto tb_extent = _tb->measure_toolbar(mc, 50);
			const auto split = bounds.right - tb_extent.cx - mc.padding2;

			auto tb_bounds = bounds;
			tb_bounds.left = split + mc.padding2 / 2;
			tb_bounds.top += (tb_bounds.height() - tb_extent.cy) / 2;

			_label_bounds = bounds;
			_label_bounds.right = bounds.left + mc.col_widths.c1;

			_text_bounds = bounds;
			if (!core::is_empty(_label)) _text_bounds.left += mc.col_widths.c1 + mc.padding2;
			_text_bounds.right = tb_bounds.left - mc.padding2;

			_tb->layout(mc, tb_bounds);
		}

		void render(render::draw_context& dc, const pointi element_offset) const override
		{
			const auto text_clr = core::color(dc.colors.foreground, dc.colors.alpha);

			if (!core::is_empty(_label))
			{
				const auto r = _label_bounds.offset(element_offset);
				dc.draw_text(_label, r, render::font_face::dialog, render::text_style::single_line, text_clr, {});
			}

			if (!core::is_empty(_text))
			{
				const auto r = _text_bounds.offset(element_offset);
				dc.draw_text(_text, r, render::font_face::dialog, render::text_style::single_line, text_clr, {});
			}

			render_children(dc, element_offset);
		}

		void update_text(const std::string_view text) const
		{
			_text = text;
			if (auto* const parent = find_frame(_parent)) parent->invalidate();
		}

		void show_menu()
		{
			if (auto* const parent = find_frame(_parent)) parent->track_menu(_tb->window_bounds(), _commands(this));
			if (auto* const parent = find_frame(_parent)) parent->invalidate();
		}

	private:
		platform::ui_scope _scope;
	};

	class date_control final : public labelled_element
	{
		core::date_t& _val;
		date_time_control_ptr _control;
		std::function<void()> _changed;

	public:
		date_control(frame& /*h*/, const std::string_view label, core::date_t& val, const bool include_time = true,
		             std::function<void()> changed = {}) :
			labelled_element(label), _val(val), _changed(std::move(changed))
		{
			_control = ui::date_input(val, [this](const core::date_t val) { on_changed(val); }, include_time);
		}

		date_control(frame& /*h*/, core::date_t& val, const bool include_time = true,
		             std::function<void()> changed = {}) : _val(val), _changed(std::move(changed))
		{
			_control = ui::date_input(val, [this](const core::date_t val) { on_changed(val); }, include_time);
		}

		void on_changed(const core::date_t val) const
		{
			_val = val;
			if (_changed) _changed();
		}

		void visit_children(core::function_ref<void(view_element&)> visit) const override
		{
			if (_control) visit(*_control);
		}

		sizei measure(render::measure_context& mc, const int cx) const override
		{
			if (!core::is_empty(_label))
			{
				const auto label_extent = mc.measure_text(_label, render::font_face::dialog,
				                                          render::text_style::single_line, cx);
				mc.col_widths.c1 = std::max(mc.col_widths.c1, label_extent.cx + mc.padding2);
				const auto control_extent = _control->measure(mc, cx - mc.col_widths.c1);
				return {mc.col_widths.c1 + control_extent.cx, default_control_height(mc)};
			}
			return {_control->measure(mc, cx).cx, default_control_height(mc)};
		}

		void layout(render::measure_context& mc, const recti bounds_in) override
		{
			bounds = bounds_in;
			_control->layout(mc, control_bounds(mc, bounds));
		}
	};

	class image_control final : public view_element
	{
		core::surface_ptr _image;
		mutable render::texture_ptr _tex;

	public:
		image_control(frame& /*h*/, const app_resource i)
		{
			files ff;
			_image = ff.image_to_surface(load_app_resource(i));
		}

		~image_control() override {}

		sizei measure(render::measure_context& /*mc*/, const int cx) const override
		{
			return core::scale_dimensions(_image->dimensions(), std::clamp(cx, 300, 500), true);
		}

		void render(render::draw_context& dc, const pointi element_offset) const override
		{
			if (!_tex)
			{
				const auto t = dc.create_texture();

				if (t && t->update(_image) != render::texture_update_result::failed)
				{
					_tex = t;
				}
			}

			if (_tex)
			{
				dc.draw_texture(_tex, bounds.offset(-element_offset));
			}
		}
	};

	class before_after_control final : public view_element
	{
		core::const_surface_ptr _before;
		core::const_surface_ptr _after;
		simple_transform _after_transform = core::simple_transform::none;

		mutable render::texture_ptr _tex_before;
		mutable render::texture_ptr _tex_after;

		mutable int _text_height = 0;

	public:
		before_after_control(core::const_surface_ptr before, core::const_surface_ptr after) :
			_before(std::move(before)), _after(std::move(after))
		{
		}

		before_after_control(core::const_surface_ptr before, const simple_transform after_transform) :
			_before(before), _after(std::move(before)), _after_transform(after_transform)
		{
		}

		static sizei transform_dimensions(sizei dims, const simple_transform t)
		{
			if (t == core::simple_transform::rot_90 || t == core::simple_transform::rot_270)
				std::swap(dims.cx, dims.cy);
			return dims;
		}

		static simple_transform preview_destination_transform(const simple_transform t)
		{
			if (t == core::simple_transform::rot_90) return core::simple_transform::rot_270;
			if (t == core::simple_transform::rot_270) return core::simple_transform::rot_90;
			return t;
		}

		sizei measure(render::measure_context& mc, const int cx) const override
		{
			_text_height = mc.text_line_height(render::font_face::dialog);

			const auto s1 = core::scale_dimensions(_before->dimensions(), cx / 2);
			const auto s2 = core::scale_dimensions(transform_dimensions(_after->dimensions(), _after_transform),
			                                       cx / 2);
			return {cx, std::max(s1.cy, s2.cy) + _text_height};
		}

		void render(render::draw_context& dc, const pointi element_offset) const override
		{
			const auto device_bounds = bounds.offset(element_offset);

			if (!_tex_before)
			{
				const auto t = dc.create_texture();

				if (t && t->update(_before) != render::texture_update_result::failed)
				{
					_tex_before = t;
				}
			}

			if (!_tex_after)
			{
				const auto t = dc.create_texture();

				if (t && t->update(_after) != render::texture_update_result::failed)
				{
					_tex_after = t;
				}
			}

			const auto center = device_bounds.center();
			constexpr auto font = render::font_face::dialog;
			const auto text_color = core::color(dc.colors.foreground, dc.colors.alpha);

			auto rImage = device_bounds;
			rImage.top += _text_height + dc.padding2;
			rImage.bottom -= dc.padding2;

			auto r1 = rImage;
			r1.right = center.x - 2;
			if (_tex_before) dc.draw_texture(_tex_before, core::scale_dimensions(_tex_before->dimensions(), r1));

			auto r2 = rImage;
			r2.left = center.x + 2;
			if (_tex_after)
			{
				const auto after_bounds = core::scale_dimensions(transform_dimensions(_tex_after->dimensions(),
				                                                                      _after_transform),
				                                                 r2);
				const auto destination_transform = preview_destination_transform(_after_transform);
				const auto after_destination = destination_transform == core::simple_transform::none
				                                   ? quadd(after_bounds)
				                                   : quadd(after_bounds).transform(destination_transform);
				dc.draw_texture(_tex_after, after_destination, recti({}, _tex_after->dimensions()), dc.colors.alpha,
				                render::texture_sampler::bilinear);
			}

			r1.top -= _text_height;
			r2.top -= _text_height;

			r1.bottom = r1.top + _text_height;
			r2.bottom = r2.top + _text_height;

			dc.draw_text(tt.before, r1, font, render::text_style::single_line_center, text_color, {});
			dc.draw_text(tt.after, r2, font, render::text_style::single_line_center, text_color, {});
		}
	};

	class settings_control final : public view_element
	{
		button_ptr _button;
		std::string _text;
		mutable sizei _extent;
		frame_id _parent = 0;

		const int button_width = 100;

	public:
		settings_control(frame& h, const std::string_view text, std::function<void(void)> f) :
			_text(text), _parent(h.id())
		{
			_button = ui::push_button(tt.button_change, std::move(f));
		}

		void visit_children(core::function_ref<void(view_element&)> visit) const override
		{
			if (_button) visit(*_button);
		}

		sizei measure(render::measure_context& mc, const int cx) const override
		{
			_extent = mc.measure_text(_text, render::font_face::dialog, render::text_style::multiline,
			                          cx - (button_width + 8));
			_extent.cx += 8;
			return {cx, std::max(_extent.cy, default_control_height(mc) + mc.padding2 * 2)};
		}

		void text(const std::string_view a)
		{
			_text = a;
			if (auto* const parent = find_frame(_parent)) parent->invalidate({});
		}

		void render(render::draw_context& dc, const pointi element_offset) const override
		{
			auto r = bounds.offset(element_offset);
			r.right -= button_width + 8;
			r = center_rect(_extent, r);

			dc.draw_text(_text, r, render::font_face::dialog, render::text_style::multiline,
			             core::color(dc.colors.foreground, dc.colors.alpha), {});
			render_children(dc, element_offset);
		}

		void layout(render::measure_context& mc, const recti bounds_in) override
		{
			bounds = bounds_in;

			auto r = bounds;
			r.right -= button_width + 8;
			r = center_rect(_extent, r);

			auto rr = bounds;
			rr.left = r.right + 8;
			rr.right = rr.left + button_width;
			rr = center_rect(sizei(button_width, 32), rr);

			_button->layout(mc, rr);
		}
	};

	class progress_control final : public view_element
	{
		std::string _text;
		recti _rect_progress;
		recti _rect_text;
		mutable sizei _text_extent;
		int64_t _pos = 0;
		frame_id _parent = 0;

	public:
		progress_control(frame& h, const std::string_view a) : _text(a), _parent(h.id()) {}

		void dispatch_event(const view_element_event& event) override
		{
			if (event.type == view_element_event_type::tick && _pos == 0)
			{
				if (auto* const parent = find_frame(_parent)) parent->invalidate({}, false);
			}
		}

		sizei measure(render::measure_context& mc, const int cx) const override
		{
			measure_text(mc);
			constexpr auto prog_height = 16;
			return {cx, std::max(100, _text_extent.cy + prog_height)};
		}

		void layout(render::measure_context& mc, const recti bounds_in) override
		{
			bounds = bounds_in;
			layout(mc);
		}

		void measure_text(render::measure_context& mc) const
		{
			_text_extent = mc.measure_text(_text, render::font_face::dialog, render::text_style::multiline,
			                               bounds.width() - 32);
			_text_extent.cx += 4;
		}

		void layout(render::measure_context& /*mc*/) { layout(); }

		void layout()
		{
			auto limit = bounds;
			if (_pos > 0) limit.bottom -= 16;
			const auto r = center_rect(_text_extent, limit);

			_rect_text.set(bounds.left, r.top, bounds.right, r.top + _text_extent.cy);
			constexpr int y_off = 4;
			_rect_progress.set(bounds.left, r.bottom + y_off, bounds.right, r.bottom + y_off + 8);
			if (auto* const parent = find_frame(_parent)) parent->invalidate();
		}

		void render(render::draw_context& dc, const pointi element_offset) const override
		{
			render_progress(dc, _rect_progress.offset(-element_offset), _pos);
			dc.draw_text(_text, _rect_text.offset(-element_offset), render::font_face::dialog,
			             render::text_style::multiline_center, core::color(dc.colors.foreground, dc.colors.alpha), {});
		}

		static void render_progress(render::draw_context& dc, const recti progress_rect, const int64_t pos)
		{
			if (!progress_rect.is_empty())
			{
				const auto cc = core::color(dc.colors.background, dc.colors.alpha).scale(1.22f);

				if (pos > 0)
				{
					dc.draw_rect(progress_rect, cc);

					auto r = progress_rect.inflate(-2);
					r.right = r.left + static_cast<int>(core::mul_div(std::min<int64_t>(pos, 1000),
					                                                  static_cast<int64_t>(r.width()), 1000ll));
					dc.draw_rect(r, core::color(0xFFFFFF, dc.colors.alpha * 0.22f));
				}
				else
				{
					dc.draw_rect(progress_rect, cc);

					const auto inner = progress_rect.inflate(-2);
					const auto segment_width = std::max(1, inner.width() / 5);
					const auto travel_width = inner.width() + segment_width;
					const auto offset = static_cast<int>(core::now_ms() / 20 % std::max(1, travel_width));
					auto segment = inner;
					segment.left += offset - segment_width;
					segment.right = segment.left + segment_width;
					dc.draw_rect(segment.intersection(inner),
					             core::color(style::colors.important_background, dc.colors.alpha));
				}
			}
		}

		void text(const std::string_view a)
		{
			_text = a;
			layout();
		}

		void message(const std::string_view m, const int64_t nn = 0, const int64_t dd = 0)
		{
			core::assert_true(platform::is_ui_thread());

			const auto text_changed = _text != m;
			const auto pos = dd > 0ll ? core::mul_div(1000ll, nn, dd) : 0ll;

			if (_pos != pos || text_changed)
			{
				_text = m;
				_pos = pos;

				if (auto* const parent = find_frame(_parent); parent && text_changed) parent->layout();
				layout();
			}
		}
	};

	class title_control final : public view_element
	{
		std::string _text;
		icon_index _icon = icon_index::none;

	public:
		title_control(const std::string_view text) : _text(text) {}

		title_control(const icon_index& icon, const std::string_view text) : _text(text), _icon(icon) {}

		const std::string& text() const { return _text; }

		void text(const std::string_view a) { _text = a; }

		sizei measure(render::measure_context& mc, const int cx) const override
		{
			const auto icon_width = _icon == icon_index::none ? 0 : mc.icon_cxy + mc.padding2;
			const auto text_extent = mc.measure_text(_text, render::font_face::title, render::text_style::multiline,
			                                         cx - icon_width);

			return {text_extent.cx + icon_width, text_extent.cy};
		}

		void render(render::draw_context& dc, const pointi element_offset) const override
		{
			auto r = bounds.offset(element_offset);
			const auto clr = core::color(dc.colors.foreground, dc.colors.alpha);

			if (_icon != icon_index::none)
			{
				auto icon_bounds = r;
				icon_bounds.right = icon_bounds.left + dc.icon_cxy;
				xdraw_icon(dc, _icon, icon_bounds, clr, {});
				r.left += dc.icon_cxy + dc.padding2;
			}

			dc.draw_text(_text, r, render::font_face::title, render::text_style::single_line, clr, {});
		}
	};

	class title_control2 final : public view_element
	{
		std::string _text1;
		std::string _text2;
		mutable sizei _text_extent1;
		mutable sizei _text_extent2;
		mutable sizei _image_extent;
		icon_index _icon = icon_index::none;
		frame_id _parent = 0;

		std::vector<core::const_surface_ptr> _surfaces;
		mutable std::vector<render::texture_ptr> _textures;
		mutable std::vector<sizei> _surface_extents;
		std::vector<recti> _surface_bounds;
		size_t _selection_overflow_count = 0;
		uint64_t _surface_generation = 0;

		const size_t max_surfaces = 7;
		// Thumbnails staged on a worker come back to the control only while it lives.
		platform::ui_scope _scope;

	public:
		// What it says, for the agent tools that describe a dialog.
		const std::string& title() const { return _text1; }
		const std::string& details() const { return _text2; }

		title_control2(frame& h, const std::string_view text, const std::string_view text2) :
			_text1(text), _text2(text2), _parent(h.id())
		{
		}

		title_control2(frame& h, const icon_index& icon, const std::string_view text, const std::string_view text2) :
			_text1(text), _text2(text2), _icon(icon), _parent(h.id())
		{
		}

		title_control2(frame& h, const std::string_view text, const std::string_view text2,
		               const std::vector<df::const_image_ptr>& images) : _text1(text), _text2(text2), _parent(h.id())
		{
			init(images);
		}

		title_control2(frame& h, const icon_index& icon, const std::string_view text, const std::string_view text2,
		               const std::vector<df::const_image_ptr>& images, const size_t selection_count) :
			_text1(text), _text2(text2), _icon(icon), _parent(h.id())
		{
			init(images);
			_selection_overflow_count = selection_count - std::min(selection_count, _surfaces.size());
		}

		title_control2(frame& h, const icon_index& icon, const std::string_view text, const std::string_view text2,
		               const std::vector<core::const_surface_ptr>& surfaces) :
			_text1(text), _text2(text2), _icon(icon), _parent(h.id())
		{
			init(surfaces);
		}

		title_control2(frame& h, const icon_index& icon, const std::string_view text, const std::string_view text2,
		               const std::vector<core::const_surface_ptr>& surfaces, const size_t selection_count) :
			_text1(text), _text2(text2), _icon(icon), _parent(h.id())
		{
			init(surfaces);
			_selection_overflow_count = selection_count - std::min(selection_count, _surfaces.size());
		}

		void init(const std::vector<df::const_image_ptr>& images)
		{
			files ff;
			constexpr sizei max_dims(128, 128);

			for (const auto& image : images)
			{
				if (df::is_valid(image))
				{
					auto surface = ff.image_to_surface(image, core::scale_dimensions(image->dimensions(), max_dims));
					if (core::is_valid(surface)) _surfaces.emplace_back(std::move(surface));
					if (_surfaces.size() >= max_surfaces) break;
				}
			}
		}

		void init(const std::vector<core::const_surface_ptr>& surfaces)
		{
			files ff;
			constexpr sizei max_dims(128, 128);

			for (const auto& surface : surfaces)
			{
				if (core::is_valid(surface))
				{
					auto fitted = ff.fit_within(surface, max_dims);
					if (core::is_valid(fitted)) _surfaces.emplace_back(std::move(fitted));
					if (_surfaces.size() >= max_surfaces) break;
				}
			}
		}

		const std::string& text() const { return _text1; }

		void text(const std::string_view a) { _text1 = a; }

		void selection(const std::string_view text, const std::vector<core::const_surface_ptr>& surfaces,
		               const size_t selection_count)
		{
			++_surface_generation;
			_text2 = text;
			_surfaces.clear();
			_textures.clear();
			_surface_extents.clear();
			_surface_bounds.clear();
			init(surfaces);
			_selection_overflow_count = selection_count - std::min(selection_count, _surfaces.size());
		}

		void selection_async(const std::vector<df::const_image_ptr>& images, const size_t selection_count,
		                     df::async_i& async)
		{
			const auto generation = ++_surface_generation;
			const auto max = max_surfaces;
			auto staged_images = images;
			auto show = _scope.guard(
				[this, generation, selection_count](const std::vector<core::const_surface_ptr>& surfaces)
			{
				if (_surface_generation != generation) return;

				selection(_text2, surfaces, selection_count);
				if (auto* const parent = find_frame(_parent))
				{
					parent->layout();
					parent->invalidate();
				}
			});

			async.queue_async(async_queue::render,
			                  [show = std::move(show), max, staged_images = std::move(staged_images), &async]() mutable
			{
				files ff;
				constexpr sizei max_dims(128, 128);
				std::vector<core::const_surface_ptr> surfaces;
				surfaces.reserve(std::min(max, staged_images.size()));

				for (const auto& image : staged_images)
				{
					if (df::is_valid(image))
					{
						auto surface = ff.image_to_surface(image,
						                                   core::scale_dimensions(image->dimensions(), max_dims));
						if (core::is_valid(surface)) surfaces.emplace_back(std::move(surface));
						if (surfaces.size() >= max) break;
					}
				}

				async.queue_ui([show, surfaces = std::move(surfaces)]() mutable { show(surfaces); });
			});
		}

		sizei measure(render::measure_context& mc, const int cx) const override
		{
			const auto icon_width = _icon == icon_index::none ? 0 : mc.icon_cxy * 2;

			_text_extent1 = mc.measure_text(_text1, render::font_face::title, render::text_style::multiline,
			                                cx - icon_width);
			_text_extent2 = mc.measure_text(_text2, render::font_face::dialog, render::text_style::multiline,
			                                cx - icon_width);

			for (int i = 0; i < 2; ++i)
			{
				const int text_height = _text_extent1.cy + _text_extent2.cy;
				const auto image_extent = measure_images(mc, std::min(cx - icon_width, cx / 2),
				                                         std::min(text_height, 100));
				const auto max_text_width = cx - (image_extent.cx + mc.padding2 + icon_width);

				_text_extent1 = mc.measure_text(_text1, render::font_face::title, render::text_style::multiline,
				                                max_text_width);
				_text_extent2 = mc.measure_text(_text2, render::font_face::dialog, render::text_style::multiline,
				                                max_text_width);

				_image_extent = image_extent;
			}

			return {cx, std::max(_text_extent1.cy + _text_extent2.cy + mc.padding2, _image_extent.cy)};
		}

		sizei measure_images(const render::measure_context& mc, const int avail_width, const int preferred_height) const
		{
			auto dims = surface_dims();

			const auto cx_slot = core::mul_div(avail_width, 2, static_cast<int>(dims.size()));

			for (auto&& d : dims)
			{
				d = core::scale_dimensions(d, sizei{cx_slot, preferred_height}, true);
			}

			auto total_width = 0;

			for (const auto& d : dims)
			{
				total_width += d.cx + mc.padding1;
			}

			if (total_width > avail_width)
			{
				for (auto&& d : dims)
				{
					d = core::scale_dimensions(d,
					                           sizei{core::mul_div(d.cx, avail_width, total_width), preferred_height},
					                           true);
				}
			}

			total_width = 0;
			auto max_height = 0;

			for (const auto& d : dims)
			{
				total_width += d.cx + mc.padding1;
				max_height = std::max(max_height, d.cy);
			}

			_surface_extents = dims;

			return {total_width, max_height};
		}

		void layout(render::measure_context& mc, const recti bounds_in) override
		{
			bounds = bounds_in;

			auto total_width = 0;

			for (const auto& d : _surface_extents)
			{
				total_width += d.cx + mc.padding1;
			}

			_surface_bounds.clear();
			_surface_bounds.reserve(_surface_extents.size());

			int x = bounds.right - (total_width + mc.padding2);

			for (const auto& d : _surface_extents)
			{
				const auto y = bounds.top + (bounds.height() - d.cy) / 2;
				_surface_bounds.emplace_back(x, y, x + d.cx, y + d.cy);
				x += d.cx + mc.padding1;
			}
		}

		std::vector<sizei> surface_dims() const
		{
			std::vector<sizei> results;
			results.reserve(_surfaces.size() + (_selection_overflow_count > 0 ? 1 : 0));

			for (const auto& s : _surfaces)
			{
				auto dimensions = s->dimensions();
				if (setting.show_rotated && core::flips_xy(s->orientation()))
				{
					std::swap(dimensions.cx, dimensions.cy);
				}
				results.emplace_back(dimensions);
			}

			if (_selection_overflow_count > 0)
			{
				results.emplace_back(results.empty() ? sizei{128, 128} : results.back());
			}

			return results;
		}

		void render(render::draw_context& dc, const pointi element_offset) const override
		{
			auto r = bounds.offset(element_offset);

			if (_icon != icon_index::none)
			{
				auto icon_bounds = r;
				r.left = icon_bounds.right = icon_bounds.left + dc.icon_cxy * 2;

				if (!_text2.empty())
				{
					icon_bounds.bottom = icon_bounds.top + _text_extent1.cy;
				}

				xdraw_icon(dc, _icon, icon_bounds, core::color(dc.colors.foreground, dc.colors.alpha), {});
			}

			if (_text2.empty())
			{
				auto text_rect1 = r;
				text_rect1.right = text_rect1.left + _text_extent1.cx;
				dc.draw_text(_text1, text_rect1, render::font_face::title, render::text_style::multiline,
				             core::color(dc.colors.foreground, dc.colors.alpha), {});
			}
			else
			{
				auto text_rect1 = r;
				text_rect1.bottom = text_rect1.top + _text_extent1.cy;
				text_rect1.right = text_rect1.left + _text_extent1.cx;

				auto text_rect2 = r;
				text_rect2.bottom -= dc.padding2;
				text_rect2.top = text_rect2.bottom - _text_extent2.cy;
				text_rect2.right = text_rect2.left + _text_extent2.cx;

				dc.draw_text(_text1, text_rect1, render::font_face::title, render::text_style::multiline,
				             core::color(dc.colors.foreground, dc.colors.alpha), {});
				dc.draw_text(_text2, text_rect2, render::font_face::dialog, render::text_style::multiline,
				             core::color(dc.colors.foreground, dc.colors.alpha), {});
			}

			if (_textures.size() != _surfaces.size()) _textures.resize(_surfaces.size());

			for (auto index = 0u; index < _surfaces.size(); ++index)
			{
				if (_textures[index]) continue;

				auto t = dc.create_texture();

				if (t && t->update(_surfaces[index]) != render::texture_update_result::failed)
					_textures[index] = std::move(t);
			}

			for (auto i = 0u; i < std::min(_surfaces.size(), _surface_bounds.size()); ++i)
			{
				const auto& texture = _textures[i];
				if (!texture) continue;
				const auto orientation = _surfaces[i]->orientation();
				const auto draw_bounds = _surface_bounds[i].offset(element_offset);
				const auto destination = setting.show_rotated
				                             ? quadd(draw_bounds).transform(core::to_simple_transform(orientation))
				                             : quadd(draw_bounds);
				const auto source_bounds = recti({}, texture->dimensions());
				const auto sampler = draw_bounds.width() < source_bounds.width() ? render::texture_sampler::bicubic
				                                                                 : render::texture_sampler::bilinear;
				dc.draw_texture(texture, destination, source_bounds, dc.colors.alpha, sampler);
			}

			if (_selection_overflow_count > 0 && _surface_bounds.size() > _surfaces.size())
			{
				const auto overflow_bounds = _surface_bounds[_surfaces.size()].offset(element_offset);
				const auto text = std::format("+{}", _selection_overflow_count);
				dc.draw_rect(overflow_bounds, core::color(style::colors.group_background, dc.colors.alpha));
				dc.draw_text(text, overflow_bounds, render::font_face::dialog, render::text_style::single_line_center,
				             core::color(dc.colors.foreground, dc.colors.alpha), {});
			}
		}
	};

	class selection_thumbnails_control final : public view_element
	{
		// The frame laid out again once the thumbnails arrive, by id: it can go while they are staged.
		frame_id _parent = 0;
		std::vector<core::const_surface_ptr> _surfaces;
		mutable std::vector<render::texture_ptr> _textures;
		mutable std::vector<sizei> _surface_extents;
		std::vector<recti> _surface_bounds;
		size_t _overflow_count = 0;
		uint64_t _surface_generation = 0;
		static constexpr size_t max_surfaces = 7;
		// Thumbnails staged on a worker come back to the control only while it lives.
		platform::ui_scope _scope;

	public:
		explicit selection_thumbnails_control(frame& parent) : _parent(parent.id()) {}

		void selection(const std::vector<core::const_surface_ptr>& surfaces, const size_t selection_count)
		{
			++_surface_generation;
			_surfaces.clear();
			_textures.clear();
			_surface_extents.clear();
			_surface_bounds.clear();

			constexpr sizei max_dims(128, 128);
			files ff;
			for (const auto& surface : surfaces)
			{
				if (core::is_valid(surface))
				{
					auto fitted = ff.fit_within(surface, max_dims);
					if (core::is_valid(fitted)) _surfaces.emplace_back(std::move(fitted));
					if (_surfaces.size() >= max_surfaces) break;
				}
			}
			_overflow_count = _surfaces.empty() ? 0 : selection_count - std::min(selection_count, _surfaces.size());
			is_visible(!_surfaces.empty());
		}

		void selection_async(const std::vector<df::const_image_ptr>& images, const size_t selection_count,
		                     df::async_i& async)
		{
			const auto generation = ++_surface_generation;
			auto staged_images = images;
			auto show = _scope.guard(
				[this, generation, selection_count](const std::vector<core::const_surface_ptr>& surfaces)
			{
				if (_surface_generation != generation) return;

				selection(surfaces, selection_count);

				if (auto* const parent = find_frame(_parent))
				{
					parent->layout();
					parent->invalidate();
				}
			});

			async.queue_async(async_queue::render,
			                  [show = std::move(show), staged_images = std::move(staged_images), &async]() mutable
			{
				files ff;
				constexpr sizei max_dims(128, 128);
				std::vector<core::const_surface_ptr> surfaces;
				surfaces.reserve(std::min(max_surfaces, staged_images.size()));

				for (const auto& image : staged_images)
				{
					if (df::is_valid(image))
					{
						auto surface = ff.image_to_surface(image,
						                                   core::scale_dimensions(image->dimensions(), max_dims));
						if (core::is_valid(surface)) surfaces.emplace_back(std::move(surface));
						if (surfaces.size() >= max_surfaces) break;
					}
				}

				async.queue_ui([show, surfaces = std::move(surfaces)]() mutable { show(surfaces); });
			});
		}

		sizei measure(render::measure_context& mc, const int cx) const override
		{
			auto dimensions = surface_dims();
			const auto slot_width = dimensions.empty() ? cx : core::mul_div(cx, 2, static_cast<int>(dimensions.size()));
			for (auto& size : dimensions) size = core::scale_dimensions(size, sizei{slot_width, 72}, true);

			auto total_width = 0;
			for (const auto size : dimensions) total_width += size.cx + mc.padding1;
			if (total_width > cx)
			{
				for (auto& size : dimensions)
					size = core::scale_dimensions(size, sizei{core::mul_div(size.cx, cx, total_width), 72}, true);
			}

			_surface_extents = dimensions;
			auto max_height = 0;
			for (const auto size : dimensions) max_height = std::max(max_height, size.cy);
			return {cx, max_height};
		}

		void layout(render::measure_context& mc, const recti bounds_in) override
		{
			bounds = bounds_in;
			_surface_bounds.clear();
			auto strip_width = 0;
			for (const auto size : _surface_extents) strip_width += size.cx;
			if (!_surface_extents.empty()) strip_width += mc.padding1 * (static_cast<int>(_surface_extents.size()) - 1);

			auto x = bounds.left + std::max(0, (bounds.width() - strip_width) / 2);
			for (const auto size : _surface_extents)
			{
				_surface_bounds.emplace_back(x, bounds.top, x + size.cx, bounds.top + size.cy);
				x += size.cx + mc.padding1;
			}
		}

		void render(render::draw_context& dc, const pointi element_offset) const override
		{
			if (_textures.size() != _surfaces.size()) _textures.resize(_surfaces.size());

			for (auto index = 0u; index < _surfaces.size(); ++index)
			{
				if (_textures[index]) continue;
				auto texture = dc.create_texture();
				if (texture && texture->update(_surfaces[index]) != render::texture_update_result::failed)
					_textures[index] = std::move(texture);
			}

			for (auto index = 0u; index < std::min(_surfaces.size(), _surface_bounds.size()); ++index)
			{
				if (!_textures[index]) continue;
				const auto draw_bounds = _surface_bounds[index].offset(element_offset);
				const auto orientation = _surfaces[index]->orientation();
				const auto destination = setting.show_rotated
				                             ? quadd(draw_bounds).transform(core::to_simple_transform(orientation))
				                             : quadd(draw_bounds);
				const auto source = recti({}, _textures[index]->dimensions());
				dc.draw_texture(_textures[index], destination, source, dc.colors.alpha,
				                draw_bounds.width() < source.width() ? render::texture_sampler::bicubic
				                                                     : render::texture_sampler::bilinear);
			}

			if (_overflow_count > 0 && _surface_bounds.size() > _surfaces.size())
			{
				const auto overflow_bounds = _surface_bounds[_surfaces.size()].offset(element_offset);
				dc.draw_rect(overflow_bounds, core::color(style::colors.group_background, dc.colors.alpha));
				dc.draw_text(std::format("+{}", _overflow_count), overflow_bounds, render::font_face::dialog,
				             render::text_style::single_line_center, core::color(dc.colors.foreground, dc.colors.alpha),
				             {});
			}
		}

	private:
		std::vector<sizei> surface_dims() const
		{
			std::vector<sizei> result;
			result.reserve(_surfaces.size() + (_overflow_count > 0 ? 1 : 0));
			for (const auto& surface : _surfaces)
			{
				auto dimensions = surface->dimensions();
				if (setting.show_rotated && core::flips_xy(surface->orientation()))
					std::swap(dimensions.cx, dimensions.cy);
				result.emplace_back(dimensions);
			}
			if (_overflow_count > 0) result.emplace_back(result.empty() ? sizei{128, 72} : result.back());
			return result;
		}
	};

	// A stack of dialog controls. The surrounding flex container already reserves this element's
	// porch, so the group adds no padding of its own.
	class group_control final : public view_elements
	{
	public:
		group_control() { init(); }

		explicit group_control(const view_element_options& style_in) : view_elements(style_in) { init(); }

	private:
		void init()
		{
			flex_container.direction = flex_direction::column;
			flex_container.wrap = flex_wrap::no_wrap;
			flex_container.align_items = flex_align::start;
		}
	};

	// Side-by-side dialog columns. A column with a preferred width keeps it and gives up space
	// under pressure; the rest share what is left. In compact mode the sharing columns are
	// capped at the widest content so a short list of check boxes is not stretched apart.
	class col_control final : public view_elements
	{
		std::vector<render::screen_units> _preferred_widths;

	public:
		bool compact = false;

		col_control() { init(); }

		explicit col_control(std::vector<view_element_ptr> controls)
		{
			init();
			for (auto& c : controls) add(std::move(c));
		}

		template <size_t N> explicit col_control(view_element_ptr (&&controls)[N])
		{
			init();
			for (auto& c : controls) add(std::move(c));
		}

		void add(view_element_ptr p, const render::screen_units width = {0})
		{
			view_elements::add(std::move(p));
			_preferred_widths.emplace_back(width);
		}

		sizei measure(render::measure_context& mc, const int cx) const override
		{
			if (_children.empty()) return {cx, 0};
			apply_column_flex(mc, cx);
			return calc_flex_layout(_children, mc, {cx, -1}, resolved_container(mc)).extent;
		}

		void layout(render::measure_context& mc, const recti bounds_in) override
		{
			apply_column_flex(mc, bounds_in.width());
			update_style_from_children();
			bounds = bounds_in;
			layout_flex_elements(_children, mc, bounds, resolved_container(mc));
		}

	private:
		void init()
		{
			flex_container.direction = flex_direction::row;
			flex_container.wrap = flex_wrap::no_wrap;
			flex_container.justify = flex_justify::center;
			flex_container.align_items = flex_align::stretch;
		}

		flex_container_layout resolved_container(const render::measure_context& mc) const
		{
			auto result = flex_container;
			result.gap.cx = core::round(mc.padding2 / mc.scale_factor);
			return result;
		}

		void apply_column_flex(render::measure_context& mc, const int cx) const
		{
			for (auto i = 0u; i < _children.size(); ++i)
			{
				auto& child_flex = _children[i]->flex;

				if (_preferred_widths[i].n > 0)
				{
					child_flex.basis = _preferred_widths[i].n * 10;
					child_flex.grow = 0.0f;
					child_flex.shrink = 1.0f;
				}
				else
				{
					child_flex.basis = 0;
					child_flex.grow = 1.0f;
					child_flex.shrink = 0.0f;
				}

				child_flex.min_size.cx = 0;
				child_flex.max_size.cx = INT_MAX;
			}

			if (!compact) return;

			const auto shared = calc_flex_layout(_children, mc, {cx, -1}, resolved_container(mc));
			auto max_width = 0;

			for (auto i = 0u; i < _children.size(); ++i)
			{
				if (_children[i]->is_visible() && _preferred_widths[i].n == 0)
				{
					max_width = std::max(max_width, _children[i]->measure(mc, shared.layout_bounds[i].width()).cx);
				}
			}

			for (auto i = 0u; i < _children.size(); ++i)
			{
				if (_children[i]->is_visible() && _preferred_widths[i].n == 0)
				{
					_children[i]->flex.max_size.cx = core::round(max_width / mc.scale_factor);
				}
			}
		}
	};

	class busy_control final : public view_element
	{
		std::string _text;
		mutable sizei _extent;
		icon_index _icon = icon_index::none;
		frame_id _parent = 0;

	public:
		busy_control(frame& h, const icon_index& icon, const std::string_view text) :
			_text(text), _icon(icon), _parent(h.id())
		{
		}

		void dispatch_event(const view_element_event& event) override
		{
			if (event.type == view_element_event_type::tick)
			{
				if (auto* const parent = find_frame(_parent)) parent->invalidate({}, false);
			}
		}

		sizei measure(render::measure_context& mc, const int cx) const override
		{
			_extent = mc.measure_text(_text, render::font_face::dialog, render::text_style::multiline, cx - 32);
			return {cx, std::max(64, _extent.cy + 8)};
		}

		void text(const std::string_view a) { _text = a; }
		// What it says is under way, for the agent tools that describe a dialog.
		const std::string& text() const { return _text; }

		static void draw_animation(render::draw_context& dc, const recti bounds_in)
		{
			auto bounds = bounds_in;
			bounds.top = bounds.bottom - 8;

			dc.draw_rect(bounds, core::color(lighten(dc.colors.background, 0.11f), dc.colors.alpha));

			const auto inner = bounds.inflate(-2);
			const auto cx = inner.width() / 5;
			const auto xx = static_cast<int>(core::now_ms() / 20 % std::max(1, inner.width()));

			auto draw_bounds = inner;
			draw_bounds.left = draw_bounds.left + xx - cx;
			draw_bounds.right = draw_bounds.left + xx + cx;
			dc.draw_rect(draw_bounds.intersection(inner),
			             core::color(style::colors.dialog_selected_background, dc.colors.alpha));
		}

		void render(render::draw_context& dc, const pointi element_offset) const override
		{
			const auto icon_width = _icon != icon_index::none ? dc.icon_cxy : 0;
			auto r = bounds.offset(element_offset);
			draw_animation(dc, r);

			r.bottom -= 16;
			r.top += (r.height() - _extent.cy) / 2;
			r.left += (r.width() - (_extent.cx + icon_width)) / 2;

			if (_icon != icon_index::none)
			{
				auto icon_bounds = r;
				icon_bounds.right = icon_bounds.left + dc.icon_cxy;
				xdraw_icon(dc, _icon, icon_bounds, core::color(dc.colors.foreground, dc.colors.alpha), {});
				r.left += dc.icon_cxy + 8;
			}

			dc.draw_text(_text, r, render::font_face::dialog, render::text_style::multiline,
			             core::color(dc.colors.foreground, dc.colors.alpha), {});
		}
	};

	// What an element holds follows it: a disabled element's controls take no input, and a hidden one's are
	// not shown, from the next time its frame finds them.
	inline void enable_element(view_element* const e, const bool enable)
	{
		if (e) e->enable(enable);
	}

	inline void enable_element(const view_element_ptr& e, const bool enable)
	{
		if (e) e->enable(enable);
	}

	inline void show_element(view_element* const e, const bool show)
	{
		if (e) e->is_visible(show);
	}

	inline void show_element(const view_element_ptr& e, const bool show)
	{
		if (e) e->is_visible(show);
	}

	class check_control final : public view_element
	{
		button_ptr _check;
		bool& _val;
		bool _is_wide_format;
		bool _collapse_child = false;
		bool _child_always_enabled = false;
		mutable sizei _check_extent;
		mutable sizei _child_extent;
		view_element_ptr _child;
		icon_index _icon = icon_index::none;
		std::string _details;

		bool child_shown() const { return _child && (!_collapse_child || _val); }
		bool child_enabled() const { return _val || _child_always_enabled; }

		void make_check(const std::string_view text, const bool is_radio, std::function<void(bool checked)> f,
		                const int radio_group)
		{
			auto on_change = [this, f = std::move(f)](const bool checked)
			{
				on_check(checked);
				if (f) f(checked);
			};
			_check = is_radio ? ui::radio_button(text, _val, std::move(on_change), radio_group)
			                  : ui::checkbox(text, _val, std::move(on_change));
		}

	public:
		check_control(frame& /*h*/, const std::string_view text, bool& val, const bool is_radio = false,
		              const bool is_wide_format = false, std::function<void(bool checked)> f = {},
		              const int radio_group = radio_group_default) : _val(val), _is_wide_format(is_wide_format)
		{
			make_check(text, is_radio, std::move(f), radio_group);
		}

		check_control(frame& /*h*/, const icon_index icon, const std::string_view text, bool& val,
		              const bool is_radio = false, const bool is_wide_format = false,
		              std::function<void(bool checked)> f = nullptr, const int radio_group = radio_group_default) :
			_val(val), _is_wide_format(is_wide_format), _icon(icon)
		{
			make_check(text, is_radio, std::move(f), radio_group);
		}

		void details(const std::string_view details) { _details = details; }

		void child(view_element_ptr child)
		{
			_child = std::move(child);
			if (_child) enable_element(_child, child_enabled());
		}

		// Opt in to collapsing: an unchecked box then shows only its label, so a long form of
		// optional fields reads as a list of the fields actually in play.
		void collapse_child_when_unchecked()
		{
			_collapse_child = true;
			if (_child) show_element(_child, _val);
		}

		// Opt in to a child that works whatever the box says: the box then says only whether what the
		// child holds is in play, as for a field written once it is changed.
		void keep_child_enabled()
		{
			_child_always_enabled = true;
			if (_child) enable_element(_child, true);
		}

		// The box, then the options it governs, which an unticked box disables.
		void visit_children(core::function_ref<void(view_element&)> visit) const override
		{
			if (_check) visit(*_check);
			if (_child) visit(*_child);
		}

		bool child_interactive() const { return child_enabled() && child_shown() && _child && _child->is_visible(); }

		void on_check(const bool checked) const
		{
			_val = checked;
			if (_child) enable_element(_child, child_enabled());
			if (_child && _collapse_child) show_element(_child, checked);
		}

		// Ticks the box from code, for example when another control makes the option
		// meaningful. The bound value and any child follow, but the change callback does
		// not run: the caller is the one making the decision.
		void checked(const bool checked)
		{
			if (_val == checked) return;
			on_check(checked);
			_check->checked(checked);
		}

		// Shows the bound value again after its owner changed it directly, as an undo or a
		// reloaded document does. checked() cannot: it compares against the bound value, which
		// already holds the new answer. The change callback does not run.
		void show_bound_value() const
		{
			on_check(_val);
			_check->checked(_val);
		}

		sizei measure(render::measure_context& mc, const int cx) const override
		{
			if (_is_wide_format)
			{
				_check_extent = _check->measure(mc, cx / 2);

				if (child_shown())
				{
					_child_extent = _child->measure(mc, cx - (_check_extent.cx + mc.padding2));
				}
				else
				{
					_child_extent = sizei(0, 0);
				}

				return {cx, std::max(_child_extent.cy, _check_extent.cy)};
			}

			_check_extent = _check->measure(mc, cx);
			auto cy_result = _check_extent.cy;
			const auto indent = mc.padding2 * 3;

			if (child_shown())
			{
				_child_extent = _child->measure(mc, cx - (indent + mc.padding2));
				cy_result += _child_extent.cy;
			}
			else
			{
				_child_extent = sizei(0, 0);
			}

			return {std::max(_check_extent.cx, _child_extent.cx + indent), cy_result};
		}

		void layout(render::measure_context& mc, const recti bounds_in) override
		{
			bounds = bounds_in;
			_check->layout(mc, recti(bounds.top_left(), _check_extent));

			// A collapsed child is hidden, so it is neither laid out nor found by its frame.
			if (!child_shown()) return;

			if (_is_wide_format)
			{
				auto child_bounds = bounds;
				child_bounds.left += _check_extent.cx + mc.padding2;
				_child->layout(mc, child_bounds);
			}
			else
			{
				const auto indent = mc.padding2 * 3;
				auto child_bounds = bounds;
				child_bounds.left += indent;
				child_bounds.top += _check_extent.cy;
				_child->layout(mc, child_bounds);
			}
		}

		bool is_control_area(const pointi loc, const pointi element_offset) const override
		{
			return child_interactive() && _child->is_control_area(loc, element_offset);
		}

		view_controller_ptr controller_from_location(ui::element_host& host, const pointi loc,
		                                             const pointi element_offset, hit_test_context& ctx) override
		{
			return child_interactive() ? _child->controller_from_location(host, loc, element_offset, ctx) : nullptr;
		}

		void dispatch_event(const view_element_event& event) override
		{
			if (event.type == view_element_event_type::initialise)
			{
				if (_child) enable_element(_child, child_enabled());
				if (_child && _collapse_child) show_element(_child, _val);
			}
		}
	};

	class button_control final : public view_element
	{
		button_ptr _button;
		icon_index _icon = icon_index::none;
		std::string _details;

	public:
		button_control(frame& /*h*/, const icon_index icon, const std::string_view title,
		               const std::string_view details, std::function<void(void)> f) : _icon(icon), _details(details)
		{
			_button = ui::command_link(icon, title, details, std::move(f));
		}

		button_control(frame& /*h*/, const std::string_view title, std::function<void(void)> f)
		{
			_button = ui::push_button(title, std::move(f));
		}

		void visit_children(core::function_ref<void(view_element&)> visit) const override
		{
			if (_button) visit(*_button);
		}

		sizei measure(render::measure_context& mc, const int cx) const override
		{
			const auto avail = cx;
			auto extent = _button->measure(mc, avail);
			if (!core::is_empty(_details)) extent.cx = std::max(avail, extent.cx);
			return extent;
		}

		void layout(render::measure_context& mc, const recti bounds_in) override
		{
			bounds = bounds_in;
			_button->layout(mc, bounds);
		}
	};

	// The buttons along a dialog's foot, centred and padding2 apart: each is padding2 larger than it asks,
	// and at least a fifth of the dialog's width however short its name. The buttons are elements of the
	// row themselves. A task panel's row, which a narrow window or a long language can make narrower than
	// its buttons, wraps them onto further lines, each centred and padding2 below the last, rather than
	// clipping one at the panel's edge.
	enum class button_row_fit
	{
		one_line,
		wrap,
	};

	class button_row : public view_elements
	{
		void init(std::vector<control_ptr> buttons, const button_row_fit fit)
		{
			// padding2 at every scale, in the logical units flex lengths are given in.
			constexpr auto snap = 8;
			const auto wrap = fit == button_row_fit::wrap;
			flex_container.wrap = wrap ? flex_wrap::wrap : flex_wrap::no_wrap;
			flex_container.justify = flex_justify::center;
			flex_container.align_items = flex_align::stretch;
			flex_container.gap = {snap, wrap ? snap : 0};

			for (auto& b : buttons)
			{
				b->room = {snap, snap};
				b->min_share = 5;
				add(std::move(b));
			}
		}

	public:
		explicit button_row(std::vector<control_ptr> buttons, const button_row_fit fit = button_row_fit::one_line)
		{
			init(std::move(buttons), fit);
		}

		template <size_t N>
		explicit button_row(control_ptr (&&buttons)[N], const button_row_fit fit = button_row_fit::one_line)
		{
			std::vector<control_ptr> vec;
			vec.reserve(N);
			for (auto& b : buttons) vec.push_back(std::move(b));
			init(std::move(vec), fit);
		}

		// The button the row was made with at index, which the row holds while it lives.
		button& button_at(const size_t index) const
		{
			auto& child = *_children.at(index);
			core::assert_true(child.kind == element_kind::control &&
			                  static_cast<control&>(child).traits.kind == control_kind::button);
			return static_cast<button&>(child);
		}
	};

	// A task panel's row of buttons, which wraps them where the panel is narrower than they are.
	template <class... Buttons> std::unique_ptr<button_row> wrapping_button_row(Buttons... buttons)
	{
		std::vector<control_ptr> row;
		(row.emplace_back(std::move(buttons)), ...);
		return std::make_unique<button_row>(std::move(row), button_row_fit::wrap);
	}

	class ok_cancel_control final : public button_row
	{
		static std::vector<control_ptr> make_buttons(dialog_frame& h, const std::string_view text,
		                                             const std::string_view cancel_text)
		{
			std::vector<control_ptr> buttons;
			buttons.push_back(ui::push_button(text, [&h] { h.close(false); }, ui::button_role::primary));
			buttons.push_back(ui::push_button(cancel_text, [&h] { h.close(true); }));
			return buttons;
		}

	public:
		ok_cancel_control(dialog_frame& h, const std::string_view text = tt.button_ok,
		                  const std::string_view cancel_text = tt.button_cancel) :
			button_row(make_buttons(h, text, cancel_text))
		{
		}
	};

	inline auto save_discard_cancel(std::function<void()> save, std::function<void()> discard,
	                                std::function<void()> cancel, const bool save_is_default = false)
	{
		const auto save_role = save_is_default ? button_role::primary : button_role::normal;
		const auto cancel_role = save_is_default ? button_role::normal : button_role::primary;
		std::vector<control_ptr> buttons;
		buttons.push_back(ui::push_button(tt.button_save, std::move(save), save_role));
		buttons.push_back(ui::push_button(tt.button_dont_save, std::move(discard)));
		buttons.push_back(ui::push_button(tt.button_cancel, std::move(cancel), cancel_role));
		return std::make_unique<button_row>(std::move(buttons), button_row_fit::wrap);
	}

	class ok_cancel_control_analyze final : public view_element
	{
		button_ptr _ok;
		button_ptr _cancel;
		button_ptr _analyze;

		mutable int _ok_width = 100;
		mutable int _cancel_width = 100;
		mutable int _analyze_width = 100;

		std::string _ok_text;
		std::string _cancel_text;
		std::string _analyze_text;

	public:
		ok_cancel_control_analyze(dialog_frame& h, const std::string_view text, std::function<void()> invoke) :
			_ok_text(text), _cancel_text(tt.button_cancel), _analyze_text(tt.button_analyze)
		{
			_analyze = ui::push_button(_analyze_text, std::move(invoke), ui::button_role::primary);
			_ok = ui::push_button(_ok_text, [&h] { h.close(false); });
			_cancel = ui::push_button(_cancel_text, [&h] { h.close(true); });
		}

		// Analyze, then OK and Cancel, as they sit from left to right.
		void visit_children(core::function_ref<void(view_element&)> visit) const override
		{
			if (_analyze) visit(*_analyze);
			if (_ok) visit(*_ok);
			if (_cancel) visit(*_cancel);
		}

		sizei measure(render::measure_context& mc, const int cx) const override
		{
			const auto ok_extent = _ok->measure(mc, cx);
			const auto cancel_extent = _cancel->measure(mc, cx);
			const auto analyze_extent = _analyze->measure(mc, cx);

			_ok_width = std::max(cx / 5, ok_extent.cx + mc.padding2);
			_cancel_width = std::max(cx / 5, cancel_extent.cx + mc.padding2);
			_analyze_width = std::max(cx / 5, analyze_extent.cx + mc.padding2);

			return {cx, std::max(std::max(ok_extent.cy, analyze_extent.cy), cancel_extent.cy) + mc.padding2};
		}

		void layout(render::measure_context& mc, const recti bounds_in) override
		{
			bounds = bounds_in;

			const auto total_button_width = _ok_width + _cancel_width + _analyze_width + 2 * mc.padding2;
			const auto button_rect = center_rect(sizei{total_button_width, bounds.height()}, bounds);

			auto ranalyze = button_rect;
			auto rok = button_rect;
			auto rcan = button_rect;

			ranalyze.right = rok.left + _analyze_width;
			rcan.left = rcan.right - _cancel_width;
			rok.left = (rok.left + rok.right - _ok_width) / 2;
			rok.right = rok.left + _ok_width;

			_analyze->layout(mc, ranalyze);
			_ok->layout(mc, rok);
			_cancel->layout(mc, rcan);
		}
	};

	class close_control final : public button_row
	{
		// Made with it, the row's only button, which the row holds while it lives.
		button& _button;

		static std::vector<control_ptr> one_button(button_ptr btn)
		{
			std::vector<control_ptr> v;
			v.push_back(std::move(btn));
			return v;
		}

		explicit close_control(button_ptr btn) : button_row(one_button(std::move(btn))), _button(button_at(0)) {}

	public:
		close_control(dialog_frame& h, const bool is_cancel = false, const std::string_view text = tt.button_close) :
			close_control(ui::push_button(text, [&h, is_cancel] { h.close(is_cancel); }, ui::button_role::primary))
		{
		}

		close_control(frame& /*h*/, std::function<void()> invoke, const std::string_view text = tt.button_close) :
			close_control(ui::push_button(text, std::move(invoke), ui::button_role::primary))
		{
		}

		void text(const std::string_view text) const { _button.text(text); }
	};

	// The results of a search, picked from with the pointer or the arrows, under the box the search is typed
	// in: drawn among a dialog's or a panel's elements, or alone in the popup under the address bar. It
	// scrolls by its own bar, and the strategy keeps which result is selected.
	class results_list final : public view_element
	{
	public:
		auto_complete_results _results;
		complete_strategy_t& _completes;
		view_scroller _scroller;
		// The frame it is drawn in, by id, which it asks to lay it out and draw it again as results arrive.
		frame_id _frame = 0;
		render::color_style _colors;
		bool _is_popup = false;
		int _height = 0;
		// Results the strategy finds come back to the list only while it lives.
		platform::ui_scope _scope;

		results_list(complete_strategy_t& completes, const bool is_popup) : _completes(completes), _is_popup(is_popup)
		{
			_scroller.moves_pixels = false;
		}

		// How tall it would be to show its results: all of them for a popup sized to fit them, otherwise
		// as many as the strategy predicts.
		int height() const { return _height; }

		void search(const std::string& text)
		{
			_completes.search(text, _scope.guard([this](auto_complete_results results)
			{ show_results(std::move(results)); }));
		}

		void invalidate_frame() const
		{
			if (auto* const f = find_frame(_frame)) f->invalidate();
		}

		void show_results(auto_complete_results results)
		{
			core::assert_true(platform::is_ui_thread());

			_results = std::move(results);
			_scroller.scroll_offset({0, 0});

			if (_completes.auto_select_first && !_results.empty())
			{
				selected(_results.front().get(), complete_strategy_t::select_type::init);
			}
			else
			{
				selected(nullptr, complete_strategy_t::select_type::init);
			}

			if (auto* const f = find_frame(_frame))
			{
				f->invalidate();
				f->layout();
			}
		}

		void step_selection(const int i)
		{
			if (_results.empty()) return;

			auto found = false;

			if (i > 0)
			{
				for (const auto& r : _results)
				{
					if (found)
					{
						selected(r.get(), complete_strategy_t::select_type::arrow);
						return;
					}

					found = _completes.selected() == r.get();
				}

				selected(_results.front().get(), complete_strategy_t::select_type::arrow);
			}
			else
			{
				for (auto r = _results.rbegin(); r != _results.rend(); ++r)
				{
					if (found)
					{
						selected(r->get(), complete_strategy_t::select_type::arrow);
						return;
					}

					found = _completes.selected() == r->get();
				}

				selected(_results.back().get(), complete_strategy_t::select_type::arrow);
			}
		}

		void selected(auto_complete_match* const i, const complete_strategy_t::select_type st)
		{
			if (_completes.selected() == i) return;

			if (auto* const current = _completes.selected())
			{
				current->set_style_bit(view_element_style::selected, false);
			}

			invalidate_frame();
			_completes.selected(i, st);

			if (i)
			{
				i->set_style_bit(view_element_style::selected, true);
				make_visible(i);
			}
		}

		void scroll_to(const int y)
		{
			const auto limit = std::max(0, _scroller.scroll_extent().cy - _scroller.client_bounds().height());
			const auto clamped = std::clamp(y, 0, limit);
			if (clamped == _scroller.scroll_offset().y) return;
			_scroller.scroll_offset({_scroller.scroll_offset().x, clamped});
			invalidate_frame();
		}

		void make_visible(const auto_complete_match* const i)
		{
			if (!i) return;

			const auto client = _scroller.client_bounds();
			const auto top = i->bounds.top - client.top;
			const auto bottom = i->bounds.bottom - client.top;
			const auto offset = _scroller.scroll_offset();

			if (top < offset.y) scroll_to(top);
			else if (bottom > offset.y + client.height()) scroll_to(bottom - client.height());
		}

		sizei measure(render::measure_context& /*mc*/, const int cx) const override { return {cx, _height}; }

		void layout(render::measure_context& mc, const recti bounds_in) override
		{
			bounds = bounds_in;

			const auto text_height = mc.text_line_height(render::font_face::dialog);
			auto y = bounds.top + mc.padding2;

			for (const auto& i : _results)
			{
				const recti row(bounds.left + mc.padding2, y, bounds.right - mc.padding2,
				                y + text_height + mc.padding1);
				i->layout(mc, row);
				y = row.bottom;
			}

			const auto content_height = y + mc.padding2 - bounds.top;
			const recti scroll_bounds{bounds.right - mc.scroll_width, bounds.top, bounds.right, bounds.bottom};
			const recti client_bounds{bounds.left, bounds.top, bounds.right - mc.scroll_width, bounds.bottom};
			_scroller.layout({client_bounds.width(), content_height}, client_bounds, scroll_bounds);

			_height = _completes.resize_to_show_results
			              ? content_height
			              : static_cast<int>(_completes.max_predictions) * (text_height + mc.padding1) +
			                    mc.padding2 * 2;
		}

		void render(render::draw_context& dc, const pointi element_offset) const override
		{
			const auto r = bounds.offset(element_offset);
			render::scoped_clip clip(dc, r);

			if (_is_popup)
			{
				const auto border_clr = core::color(core::emphasize(_colors.background, 0.123f), dc.colors.alpha);
				dc.draw_border(r.inflate(-3), r, border_clr, border_clr);
			}

			if (_results.empty())
			{
				const auto text = _completes.no_results_message();

				if (!core::is_empty(text))
				{
					dc.draw_text(text, r.inflate(-32), render::font_face::title, render::text_style::multiline_center,
					             core::color(dc.colors.foreground, dc.colors.alpha), {});
				}
			}
			else
			{
				const auto offset = element_offset - _scroller.scroll_offset();

				for (const auto& i : _results)
				{
					i->render(dc, offset);
				}
			}

			offset_draw_context moved(dc, element_offset);
			_scroller.draw_scroll(moved);
		}

		bool wheel(const pointi loc, const pointi element_offset, const int delta) override
		{
			if (!bounds.offset(element_offset).contains(loc) || !_scroller.can_scroll()) return false;
			scroll_to(_scroller.scroll_offset().y - delta / 2);
			return true;
		}

		// A press anywhere on the list is the list's - on a result, its bar or the space below them - so a
		// dialog is not moved by it.
		bool is_control_area(const pointi loc, const pointi element_offset) const override
		{
			return is_visible() && bounds.offset(element_offset).contains(loc);
		}

		view_controller_ptr controller_from_location(ui::element_host& host, const pointi loc,
		                                             const pointi element_offset, hit_test_context& ctx) override
		{
			if (!bounds.offset(element_offset).contains(loc)) return nullptr;

			const auto bar = _scroller.scroll_bounds().offset(element_offset);

			if (_scroller.can_scroll() && ctx.occluded(bar))
			{
				return std::make_unique<scroll_controller>(host, _scroller, bar, element_offset);
			}

			const auto offset = element_offset - _scroller.scroll_offset();

			for (const auto& r : _results)
			{
				if (auto controller = r->controller_from_location(host, loc, offset, ctx)) return controller;
			}

			return nullptr;
		}
	};

	using results_list_ptr = std::unique_ptr<results_list>;

	// The popup the address bar's results show in: a frame of its own, over everything else, which the list frame
	// makes over the window it is given and owns.
	class list_frame final : public ::view_host
	{
	public:
		results_list_ptr _list;
		// The window the popup belongs to, by id.
		frame_id _owner = 0;
		frame_ptr _frame;

		void init(ui::frame& owner, complete_strategy_t& completes, const frame_style& style)
		{
			core::assert_true(!_frame);

			_list = std::make_unique<results_list>(completes, true);
			_list->_colors = style.colors;
			_frame = owner.create_frame(*this, style);
			_list->_frame = frame().id();
			_owner = owner.id();
		}

		int height() const { return _list->height(); }

		const auto_complete_results& results() const { return _list->_results; }

		void search(const std::string& text) const { _list->search(text); }

		void show_results(auto_complete_results results) const { _list->show_results(std::move(results)); }

		void step_selection(const int i) const { _list->step_selection(i); }

		void selected(auto_complete_match* const i, const complete_strategy_t::select_type st) const
		{
			_list->selected(i, st);
		}

		void on_window_layout(render::measure_context& mc, const sizei extent, const bool is_minimized) override
		{
			if (is_minimized) return;

			_extent = extent;
			_list->layout(mc, recti(extent));

			// A popup sized to its results grows and shrinks with them, and goes when there are none.
			if (_list->_completes.resize_to_show_results)
			{
				const auto r = frame().window_bounds();

				if (r.height() != _list->height())
				{
					frame().window_bounds(recti(r.left, r.top, r.right, r.top + _list->height()),
					                      !_list->_results.empty());
				}
			}

			frame().invalidate();
		}

		void on_window_paint(render::draw_context& dc) override
		{
			dc.frame_has_focus = true;
			_list->render(dc, {});

			if (auto* const c = active_controller())
			{
				c->draw(dc);
			}

			if (setting.show_debug_info && active_controller())
			{
				const auto c = core::color(1.0f, 0.0f, 0.0f, dc.colors.alpha);
				const auto pad = core::round(2 * dc.scale_factor);
				dc.draw_border(_controller_bounds, _controller_bounds.inflate(pad), c, c);
			}
		}

		bool on_event(const ui::frame_event& event) override
		{
			return ui::dispatch_or(event, [this](const ui::frame_event& e) { return view_host::on_event(e); },
			                       [this](const ui::wheel_event& e) -> bool
			{
				if (e.axis != platform::wheel_axis::vertical) return false;
				const auto handled = _list->wheel(e.loc, {}, e.delta);
				update_controller(e.loc);
				return handled;
			});
		}

		ui::frame& frame() const override { return _frame ? *_frame : no_frame(); }

		ui::frame& owner() override
		{
			auto* const f = find_frame(_owner);
			return f ? *f : no_frame();
		}

		view_controller_ptr controller_from_location(const pointi loc, hit_test_context& ctx) override
		{
			return _list->controller_from_location(*this, loc, {}, ctx);
		}

		void controller_changed() override {}

		void track_menu(const recti /*recti*/, const std::vector<command_ptr>& /*commands*/) override {}

		void invalidate_view(const view_invalid /*invalid*/) override {}

		void invalidate_element(const view_element& /*e*/) override { frame().invalidate(); }
	};

	using list_window_ptr = std::unique_ptr<list_frame>;

	class search_control final : public view_element
	{
		std::string& _val;
		complete_strategy_t& _completes;

		edit_ptr _edit;
		toolbar_ptr _tb;
		results_list_ptr _list;
		mutable int _edit_line_height;

	public:
		// What the strategy hands back to the control comes back only while it lives.
		platform::ui_scope _scope;

		search_control(frame& h, std::string& v, complete_strategy_t& s) : _val(v), _completes(s)
		{
			edit_styles e_style;
			e_style.font = render::font_face::title;
			e_style.capture_key_down = [this](const platform::key c, const platform::key_state keys)
			{
				return key_down(c, keys);
			};
			_edit = ui::text_input(v, [this](const std::string_view text) { edit_change(text); }, e_style);

			if (s.folder_select_button)
			{
				constexpr toolbar_styles styles;
				const auto c = std::make_shared<command>();
				c->icon = icon_index::folder;
				// Shared, as a command is, so it reaches the control only while it lives.
				c->invoke = _scope.guard([this] { browse_for_folder(); });
				_tb = ui::make_toolbar(styles, {c});
			}

			_list = std::make_unique<results_list>(s, false);
			_list->_frame = h.id();
		}

		~search_control() override
		{
			_list.reset();
			_edit.reset();
		}

		void dispatch_event(const view_element_event& event) override
		{
			if (event.type == view_element_event_type::initialise)
			{
				_completes.initialise(_list->_scope.guard([list = _list.get()](auto_complete_results results)
				{ list->show_results(std::move(results)); }));
			}
		}

		void browse_for_folder() const
		{
			core::folder_path path;

			if (core::is_path(_val))
			{
				path = core::folder_path(_val);
			}

			if (platform::browse_for_folder(path))
			{
				_edit->text(path.text());
				edit_change(path.text());
				_edit->select_all();
				_edit->focus();
			}
		}

		// Text the list chose: it becomes the value without being searched for again.
		void update_edit_text(const std::string_view text) const
		{
			_val = text;
			_edit->text(text);
		}

		void edit_change(const std::string_view text) const
		{
			_val = text;
			_list->search(_val);
		}

		void visit_children(core::function_ref<void(view_element&)> visit) const override
		{
			if (_edit) visit(*_edit);
			if (_tb) visit(*_tb);
			if (_list) visit(*_list);
		}

		sizei measure(render::measure_context& mc, const int cx) const override
		{
			_edit_line_height = mc.text_line_height(render::font_face::title) + 16;
			const auto line_height = mc.text_line_height(render::font_face::dialog);
			// As the list lays its rows out: each a line and padding1 tall, with padding2 above and below them.
			const auto list_height = _completes.rows_shown
			                             ? static_cast<int>(_completes.rows_shown) * (line_height + mc.padding1) +
			                                   mc.padding2 * 2
			                             : line_height * 16;
			return {cx, list_height + _edit_line_height + mc.padding2};
		}

		void layout(render::measure_context& mc, const recti bounds_in) override
		{
			bounds = bounds_in;

			auto edit_bounds = bounds;
			edit_bounds.bottom = edit_bounds.top + _edit_line_height;

			if (_completes.folder_select_button)
			{
				const auto tb_extent = _tb->measure_toolbar(mc, 50);
				const auto split = edit_bounds.right - tb_extent.cx - mc.padding2;
				auto tb_bounds = edit_bounds;
				tb_bounds.left = split + mc.padding2 / 2;
				tb_bounds.top += (tb_bounds.height() - tb_extent.cy) / 2;
				edit_bounds.right = split;

				_tb->layout(mc, tb_bounds);
			}

			_edit->layout(mc, edit_bounds);

			auto search_bounds = bounds;
			search_bounds.top = search_bounds.top + _edit_line_height + mc.padding2;
			_list->layout(mc, search_bounds);
		}

		bool key_down(const platform::key key_code, const platform::key_state /*keys*/) const
		{

			if (key_code == platform::key::up)
			{
				_list->step_selection(-1);
				return true;
			}

			if (key_code == platform::key::down)
			{
				_list->step_selection(1);
				return true;
			}

			return false;
		}

		void focus() const
		{
			if (_edit)
			{
				_edit->focus();
			}
		}
	};
}

class dialog;

// The windows of the dialogs showing now, oldest first - those waiting on an answer, and those saying what is under
// way: what the agent tools describe, and answer or wait out (app_mcp_ui.cpp) - each by its id, so one that has gone
// is passed over. Never destroyed: a dialog takes itself off as it goes, and one that outlives main - still held by
// something static - goes after a static here would have.
inline std::vector<ui::frame_id>& open_dialogs()
{
	static auto* const dialogs = new std::vector<ui::frame_id>();
	return *dialogs;
}

// The dialog showing in the window with this id; null once it has gone.
dialog* find_dialog(ui::frame_id id);

// A dialog over a window: its controls, laid out in a column, and the window it shows them in, which it makes and owns.
// Whoever makes it owns it - a local of the function that asks, or of whatever waits on the work it shows - and what
// must find it again later keeps its window's id (find_dialog).
class dialog final : public view_host
{
public:
	view_scroller _scroller;
	std::vector<view_element_ptr> _controls;
	ui::dialog_frame_ptr _frame;
	// The window the dialog is over, by id: disabled while the dialog shows, though it may go first.
	ui::frame_id _parent = 0;
	bool _parent_disabled = false;
	bool _center = false;
	bool _resize = false;
	// The size last asked of the window to fit the controls, so a layout the window answers with another
	// size cannot ask again and again.
	sizei _fitted_extent;
	ui::focus_snapshot _parent_focus;
	int _layout_height = 0;
	int _layout_width = 0;
	render::screen_units _max_height = {0};
	render::screen_units _max_width = {0};
	core::color _background = core::color(ui::style::colors.dialog_background);
	core::color _clr = core::color(ui::style::colors.dialog_text);
	render::column_widths _label_width;
	std::function<void()> _close_cb;
	// Controls held outside the scrolling body so a title and actions such as Close stay in place.
	size_t _pinned_header = 0;
	size_t _pinned_footer = 0;
	// Shows work under way - a status, with or without a Cancel - rather than asking a question: the agent tools wait
	// it out, as they wait out a task's progress, rather than answer it (app_mcp_ui.cpp).
	bool _shows_work = false;
	// What reaches the dialog from a worker, or from what it shows, comes only while it lives.
	platform::ui_scope _scope;

	dialog(const dialog& other) = delete;
	dialog& operator=(const dialog& other) = delete;

	explicit dialog(ui::frame& parent) : _parent(parent.id())
	{
		live_dialogs().push_back(this);
		_parent_focus = ui::save_focus();
		disable_parent();
	}

	static std::vector<dialog*>& live_dialogs()
	{
		static auto* const dialogs = new std::vector<dialog*>();
		return *dialogs;
	}

	void create_frame()
	{
		if (auto* const parent = ui::find_frame(_parent)) _frame = parent->create_dlg(*this);

		// Creating the dialog's window can fail - desktop heap exhaustion, or a request made while the
		// session is ending. frame() answers ui::no_frame() in its place, as for any absent window: every
		// call site opening a dialog would otherwise have to test for null, and none of the dozens do.
		if (!_frame)
		{
			core::log(__FUNCTION__, "dialog window could not be created");
		}

		// The body's controls are found again where a scroll moved them.
		_scroller.scroll_child_controls = true;
	}

	// Controls split into [0, header_end) pinned above, [header_end, body_end) scrolling, then pinned below.
	size_t header_end() const { return std::min(_pinned_header, _controls.size()); }

	size_t body_end() const
	{
		auto footer = _pinned_footer;
		if (!footer && !_controls.empty() && dynamic_cast<const ui::button_row*>(_controls.back().get()))
		{
			footer = _controls.size() >= 2 &&
			                 dynamic_cast<const divider_element*>(_controls[_controls.size() - 2].get())
			             ? 2
			             : 1;
		}
		return std::max(header_end(), _controls.size() - std::min(footer, _controls.size()));
	}

	bool is_split() const { return header_end() > 0 || body_end() < _controls.size(); }

	~dialog() override
	{
		// A status dialog closes by going, and an entry left behind would read as a dialog still holding input.
		std::erase(live_dialogs(), this);
		unlist_as_open();
		enable_parent();
		_controls.clear();
		frame().destroy();
		ui::restore_focus(_parent_focus);
	}

	void disable_parent()
	{
		if (_parent_disabled) return;
		if (auto* const parent = ui::find_frame(_parent)) parent->enable(false);
		_parent_disabled = true;
	}

	void enable_parent()
	{
		if (!_parent_disabled) return;
		if (auto* const parent = ui::find_frame(_parent)) parent->enable(true);
		_parent_disabled = false;
	}

	void layout() const { frame().layout(); }

	void close(const bool is_cancel) const { frame().close(is_cancel); }

	bool is_canceled() const { return frame().is_canceled(); }

	// Among open_dialogs() from now until it is taken off, or goes.
	void list_as_open()
	{
		unlist_as_open();
		open_dialogs().emplace_back(frame().id());
	}

	void unlist_as_open() const
	{
		const auto id = frame().id();
		std::erase_if(open_dialogs(), [id](const ui::frame_id d) { return d == id || !ui::find_frame(d); });
	}

	void wait_for_close() const { frame().wait_for_close(); }

	void show_status(icon_index icon, const std::string_view text, const render::screen_units cx = {33},
	                 const render::screen_units cy = {66})
	{
		disable_parent();
		const auto scale_factor = frame().scale_factor();
		const auto extent = sizei{cx * scale_factor, cy * scale_factor};
		// Same anchor as show_modal, so a flow that alternates between busy and question phases
		// keeps its window in one place instead of hopping.
		frame().position(center_rect(extent, platform::desktop_bounds(true)));

		std::vector<view_element_ptr> controls;
		controls.push_back(std::make_unique<ui::busy_control>(frame(), icon, text));
		show_controls(std::move(controls), cx, cy);
		_shows_work = true;
		layout();
		frame().show(true);
		list_as_open();
	}

	void show_cancel_status(icon_index icon, const std::string_view text, const std::function<void()>& cb,
	                        const render::screen_units cx = {33}, const render::screen_units cy = {66})
	{
		disable_parent();
		_close_cb = [this, cb]
		{
			if (cb)
			{
				cb();
			}
			frame().close(true);
		};

		const auto scale_factor = frame().scale_factor();
		const auto extent = sizei{cx * scale_factor, cy * scale_factor};
		frame().position(center_rect(extent, platform::desktop_bounds(true)));

		std::vector<view_element_ptr> controls;
		controls.push_back(std::make_unique<ui::busy_control>(frame(), icon, text));
		controls.push_back(std::make_unique<ui::close_control>(frame(), _close_cb, tt.button_cancel));
		show_controls(std::move(controls), cx, cy);
		_shows_work = true;
		layout();
		frame().show(true);
		list_as_open();
	}

	void show_message(icon_index icon, const std::string_view title, const std::string_view text,
	                  const render::screen_units cx = {33})
	{
		std::vector<view_element_ptr> controls;
		controls.push_back(std::make_unique<ui::title_control2>(frame(), icon, title, text));
		controls.push_back(std::make_unique<divider_element>());
		controls.push_back(std::make_unique<ui::close_control>(frame()));
		show_modal(std::move(controls), cx);
	}

	template <std::same_as<std::vector<view_element_ptr>> Vec>
	ui::close_result show_modal(Vec&& controls, const render::screen_units cx = {44},
	                            const render::screen_units cy = {88})
	{
		disable_parent();
		const auto scale_factor = frame().scale_factor();
		const auto extent = sizei{cx * scale_factor, cy * scale_factor};
		frame().position(center_rect(extent, platform::desktop_bounds(true)));
		show_controls(std::forward<Vec>(controls), cx, cy);
		frame().show(true);

		list_as_open();
		const auto result = frame().wait_for_close();
		unlist_as_open();

		_controls.clear();

		// A dialog the caller keeps after its modal loop shows nothing until it is shown again: the gesture under the
		// pointer and the close callback, which holds whatever the caller gave it, go with what it showed.
		reset_controller();
		_close_cb = {};

		enable_parent();
		ui::restore_focus(_parent_focus);
		return result;
	}

	template <size_t N>
	ui::close_result show_modal(view_element_ptr (&&controls)[N], const render::screen_units cx = {44},
	                            const render::screen_units cy = {88})
	{
		std::vector<view_element_ptr> vec;
		vec.reserve(N);
		for (auto& c : controls) vec.push_back(std::move(c));
		return show_modal(std::move(vec), cx, cy);
	}

	template <std::same_as<std::vector<view_element_ptr>> Vec>
	void show_controls(Vec&& controls, const render::screen_units max_width, const render::screen_units max_height)
	{
		_max_width = max_width;
		_max_height = max_height;
		_center = true;
		_shows_work = false;

		initialise(std::forward<Vec>(controls));

		frame().layout();
		frame().focus_first();
	}

	template <size_t N>
	void show_controls(view_element_ptr (&&controls)[N], const render::screen_units max_width,
	                   const render::screen_units max_height)
	{
		std::vector<view_element_ptr> vec;
		vec.reserve(N);
		for (auto& c : controls) vec.push_back(std::move(c));
		show_controls(std::move(vec), max_width, max_height);
	}

	void initialise(std::vector<view_element_ptr> controls)
	{
		// The gesture under the pointer is on an element of the outgoing set, which goes now.
		reset_controller();

		// The outgoing elements take their controls, and any panes of their own, with them.
		_controls = std::move(controls);

		for (const auto& c : _controls)
		{
			view_element_event e{view_element_event_type::initialise, this};
			c->dispatch_event(e);
		}
	}

	void invalidate_view(const view_invalid /*invalid*/) override {}

	void invalidate_element(const view_element& /*e*/) override { frame().invalidate(); }

	void scroll_controls() override { layout(); }

	void layout(render::measure_context& mc)
	{
		const auto scale_factor = frame().scale_factor();

		const auto work_area = platform::desktop_bounds(true);
		const auto max_width = std::min(work_area.width(), _max_width * scale_factor);
		const auto max_height = std::min(work_area.height(), _max_height * scale_factor);

		const auto layout_padding = core::round(mc.padding1 / mc.scale_factor);
		auto avail_bounds = recti(0, 0, max_width, max_height);
		avail_bounds.right -= mc.scroll_width;

		mc.col_widths = {};
		flex_container_layout column;
		column.direction = flex_direction::column;
		column.wrap = flex_wrap::no_wrap;
		column.align_items = flex_align::start;
		column.padding = {layout_padding, layout_padding};

		const auto split_header = header_end();
		const auto split_body = body_end();
		const std::span<const view_element_ptr> all(_controls);
		const auto header = all.subspan(0, split_header);
		const auto body = all.subspan(split_header, split_body - split_header);
		const auto footer = all.subspan(split_body);

		auto header_height = 0;

		if (!header.empty())
		{
			header_height = layout_flex_elements(header, mc, avail_bounds, column).cy;
		}

		// The footer height has to be known before the body can be given the space that is left.
		auto footer_height = 0;

		if (!footer.empty())
		{
			footer_height = layout_flex_elements(footer, mc, avail_bounds, column).cy;
		}

		auto body_bounds = avail_bounds;
		body_bounds.top = header_height;
		body_bounds.bottom = std::max(header_height, max_height - footer_height);

		const auto height = layout_flex_elements(body, mc, body_bounds, column).cy;
		const auto show_scroller = height > body_bounds.height();
		const auto padding_right = show_scroller ? mc.scroll_width : 0;

		const auto client_height = std::min(height, body_bounds.height());

		_layout_height = header_height + client_height + footer_height;
		_layout_width = std::min(max_width, avail_bounds.width() + padding_right);

		if (!footer.empty())
		{
			layout_flex_elements(footer, mc, {0, header_height + client_height, avail_bounds.right, _layout_height},
			                     column);
		}

		const auto client_bottom = header_height + client_height;
		const auto scroll_inset = mc.padding1;
		// Inset so the bar sits in the gutter rather than against the dialog border.
		const recti scroll_bounds{_layout_width - padding_right + scroll_inset, header_height + scroll_inset,
		                          _layout_width - scroll_inset, client_bottom - scroll_inset};
		const recti client_bounds{0, header_height, _layout_width - padding_right, client_bottom};
		_scroller.layout({client_bounds.width(), height}, client_bounds, scroll_bounds);
		_label_width = mc.col_widths;
		frame().invalidate();

		// Content that arrives once the dialog is up - a title's thumbnails - changes the room the controls
		// need, and a window left at its first size clips them or stands half empty. It follows them, about
		// the centre it already has, so the dialog grows or shrinks in place rather than jumping.
		const sizei fitted{_layout_width, _layout_height};
		const auto refit = !_center && !_resize && frame().is_visible() && _extent != fitted &&
		                   _fitted_extent != fitted;

		if (_center || _resize || refit)
		{
			const auto existing_bounds = frame().window_bounds();
			const auto placement_area = platform::desktop_bounds(true);
			auto bounds = _center ? center_rect(fitted, placement_area)
			              : refit ? center_rect(fitted, existing_bounds)
			                      : recti(existing_bounds.left, existing_bounds.top,
			                              existing_bounds.left + _layout_width, existing_bounds.top + _layout_height);

			if (refit)
			{
				bounds = bounds.offset(std::max(0, placement_area.left - bounds.left),
				                       std::max(0, placement_area.top - bounds.top));
				bounds = bounds.offset(std::min(0, placement_area.right - bounds.right),
				                       std::min(0, placement_area.bottom - bounds.bottom));
			}

			frame().position(bounds);
			_fitted_extent = fitted;
			_center = false;
			_resize = false;
		}
	}

	// The pinned header and footer stay where they are laid out; the body moves with the scroll.
	void visit_elements(core::function_ref<void(view_element&, pointi)> visit) override
	{
		const auto offset = -_scroller.scroll_offset();
		const auto split_header = header_end();
		const auto split_body = body_end();

		for (auto i = 0u; i < _controls.size(); ++i)
		{
			const auto in_body = i >= split_header && i < split_body;
			if (_controls[i]) visit(*_controls[i], in_body ? offset : pointi{});
		}
	}

	void scroll_to(const view_element* const focus)
	{
		for (const auto& c : _controls)
		{
			if (c->is_visible() && c.get() == focus)
			{
				_scroller.scroll_offset(*this, 0, c->bounds.top - 32);
			}
		}
	}

	void on_window_layout(render::measure_context& mc, const sizei extent, const bool /*is_minimized*/) override
	{
		_extent = extent;
		layout(mc);
	}

	void on_window_paint(render::draw_context& dc) override
	{
		dc.col_widths = _label_width;

		const auto offset = -_scroller.scroll_offset();
		const auto split_header = header_end();
		const auto split_body = body_end();
		const auto clip_body = is_split();

		for (auto i = 0u; i < split_header; ++i)
		{
			const auto& c = _controls[i];
			if (c->is_visible()) c->render(dc, {0, 0});
		}

		if (clip_body) dc.clip_bounds(_scroller.client_bounds());

		for (auto i = split_header; i < split_body; ++i)
		{
			const auto& c = _controls[i];
			if (c->is_visible()) c->render(dc, offset);
		}

		if (clip_body) dc.restore_clip();

		for (auto i = split_body; i < _controls.size(); ++i)
		{
			const auto& c = _controls[i];
			if (c->is_visible()) c->render(dc, {0, 0});
		}

		_scroller.draw_scroll(dc);

		const auto border_outside = recti(0, 0, _layout_width, _layout_height);
		const auto clr = core::color(0xffffff, 0.22f);
		dc.draw_border(border_outside.inflate(-2), border_outside, clr, clr);

		if (auto* const c = active_controller())
		{
			c->draw(dc);
		}
	}

	bool on_event(const ui::frame_event& event) override
	{
		return ui::dispatch_or(event, [this](const ui::frame_event& e) { return view_host::on_event(e); },
		                       [this](const ui::tick_event&) { tick(); }, [this](const ui::wheel_event& e) -> bool
		{ return on_wheel(e); }, [this](const ui::dpi_changed_event&) { dpi_changed(); });
	}

	void tick()
	{
		for (const auto& c : _controls)
		{
			view_element_event e{view_element_event_type::tick, this};
			c->dispatch_event(e);
		}
	}

	void populate()
	{
		for (const auto& c : _controls)
		{
			view_element_event e{view_element_event_type::populate, this};
			c->dispatch_event(e);
		}
	}

	// Offers loc to each shown element that can answer for it, with where its content sits - the body's moved
	// by the scroll, and passed over where the pinned header or footer covers it - until f answers true.
	template <typename F> bool first_at(const pointi loc, F&& f) const
	{
		const auto offset = -_scroller.scroll_offset();
		const auto split_header = header_end();
		const auto split_body = body_end();
		const auto clip_body = is_split();

		for (auto i = 0u; i < _controls.size(); ++i)
		{
			const auto& e = _controls[i];
			if (!e->is_visible()) continue;
			const auto in_body = i >= split_header && i < split_body;
			if (in_body && clip_body && !_scroller.client_bounds().contains(loc)) continue;
			if (f(e, in_body ? offset : pointi{})) return true;
		}

		return false;
	}

	// A list among the controls - a search's results - scrolls by itself before the dialog does.
	bool on_wheel(const platform::wheel_event& e)
	{
		if (e.axis != platform::wheel_axis::vertical) return false;
		if (first_at(e.loc, [&e](const view_element_ptr& element, const pointi offset)
		{ return element->wheel(e.loc, offset, e.delta); }))
			return true;

		_scroller.offset(*this, 0, -(e.delta / 2));
		return _scroller.can_scroll();
	}

	// The dialog's window, or ui::no_frame() where it could not be made.
	ui::dialog_frame& frame() const override { return _frame ? *_frame : ui::no_frame(); }

	ui::frame& owner() override { return frame(); }

	void controller_changed() override {}

	view_controller_ptr controller_from_location(const pointi loc, hit_test_context& ctx) override
	{
		if (_scroller.can_scroll() && ctx.occluded(_scroller.scroll_bounds()))
		{
			return std::make_unique<scroll_controller>(*this, _scroller, _scroller.scroll_bounds());
		}

		view_controller_ptr result;

		first_at(loc, [&](const view_element_ptr& e, const pointi offset)
		{
			result = e->controller_from_location(*this, loc, offset, ctx);
			return result != nullptr;
		});

		return result;
	}

	bool is_control_area(const pointi loc) override
	{
		// Without this the frame treats the scrollbar as caption and drags the whole dialog.
		if (_scroller.can_scroll() && _scroller.scroll_bounds().contains(loc))
		{
			return true;
		}

		return first_at(loc, [&](const view_element_ptr& e, const pointi offset)
		{ return e->is_control_area(loc, offset); });
	}

	void track_menu(const recti /*bounds*/, const std::vector<ui::command_ptr>& /*commands*/) override {}

	void dpi_changed()
	{
		for (const auto& c : _controls)
		{
			view_element_event e{view_element_event_type::dpi_changed, this};
			c->dispatch_event(e);
		}

		frame().invalidate();
		_resize = true;
	}
};

using dialog_ptr = std::unique_ptr<dialog>;

inline dialog* find_dialog(const ui::frame_id id)
{
	if (id == 0) return nullptr;
	auto* const f = ui::find_frame(id);
	if (!f) return nullptr;
	for (dialog* const d : dialog::live_dialogs())
	{
		if (d && d->_frame.get() == f) return d;
	}
	return nullptr;
}

// The frame with this id while it lives, else ui::no_frame(): what a dialog asked for later is shown over, which
// answers cancelled once that frame has gone.
inline ui::frame& frame_or_none(const ui::frame_id id)
{
	auto* const f = ui::find_frame(id);
	return f ? *f : ui::no_frame();
}

inline dialog_ptr make_dlg(ui::frame& parent)
{
	auto result = std::make_unique<dialog>(parent);
	result->create_frame();
	return result;
}

class wallpaper_control final : public view_element
{
	bool& _maximize;
	ui::frame_id _parent = 0;
	file_load_result _loaded;
	mutable render::texture_ptr _tex;

public:
	wallpaper_control(ui::frame& h, file_load_result loaded, bool& maximize) :
		_maximize(maximize), _parent(h.id()), _loaded(std::move(loaded))
	{
	}

	void refresh() const
	{
		if (auto* const parent = ui::find_frame(_parent)) parent->invalidate({}, false);
	}

	sizei measure(render::measure_context& /*mc*/, const int cx) const override
	{
		const auto desktop = platform::desktop_bounds(true);
		const auto cy = core::mul_div(cx, desktop.height(), desktop.width());
		return {cx, cy};
	}

	void render(render::draw_context& dc, const pointi /*element_offset*/) const override
	{
		const auto max_dim = std::max(bounds.width(), bounds.height());
		const auto max_dims = _maximize ? sizei(max_dim, max_dim) : bounds.extent();
		const auto dimensions = core::scale_dimensions(_loaded.dimensions(), max_dims);
		const auto bg = ui::style::colors.desktop_background;

		if (!_tex)
		{
			const auto t = dc.create_texture();

			if (t && t->update(_loaded.to_surface(dimensions)) != render::texture_update_result::failed)
			{
				_tex = t;
			}
		}

		dc.draw_rect(bounds, core::color(bg, dc.colors.alpha));

		if (_tex)
		{
			const auto dst = recti(bounds.center() - sizei(dimensions.cx / 2, dimensions.cy / 2), dimensions)
			                     .intersection(bounds);
			const auto texture_dimensions = _tex->dimensions();

			const double sx = dst.width() / static_cast<double>(texture_dimensions.cx);
			const double sy = dst.height() / static_cast<double>(texture_dimensions.cy);

			const auto texture_scale = std::max(sx, sy);
			const auto cx_tex = dst.width() / texture_scale;
			const auto cy_tex = dst.height() / texture_scale;
			const auto x_tex = (texture_dimensions.cx - cx_tex) / 2;
			const auto y_tex = (texture_dimensions.cy - cy_tex) / 3; // Bias to show top of image

			const rectd rect_tex(x_tex, y_tex, cx_tex, cy_tex);

			dc.draw_texture(_tex, dst, rect_tex.round());
		}
	}
};

inline view_element_ptr set_padding(view_element_ptr e, const int cx = 8, const int cy = 4)
{
	e->padding.cx = static_cast<int16_t>(cx);
	e->padding.cy = static_cast<int16_t>(cy);
	return e;
}

inline view_element_ptr set_margin(view_element_ptr e, const int cx = 8, const int cy = 4)
{
	e->margin.cx = static_cast<int16_t>(cx);
	e->margin.cy = static_cast<int16_t>(cy);
	return e;
}
