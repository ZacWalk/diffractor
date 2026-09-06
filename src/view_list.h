// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The row list the task views share (Rename, Import, Sync, Convert/Metadata/Date, Tags).
// review_list lays out its rows under the band of headings every headed table shares - a click on a heading sorts
// the rows by its column, a second the other way and a third back to the review's own order, and the divider after a
// column resizes it, the columns fitting their content - scrolls by the wheel, keeps the rows picked out and the
// keyboard's cursor among them, which the keys move and Copy takes, and tracks a run's progress and then, in a Status
// column after the review's own, what it did to each row; view_command_status is the status a run reports through;
// view_controls_host pairs the list with its controls panel; and the CollisionPolicy control is defined once here
// for every operation that writes to a destination.

#pragma once

#include "model.h"
#include "ui_view.h"
#include "ui_controllers.h"
#include "ui_elements.h"
#include "ui_dialog.h"
#include "libdesktop/ui/list_selection.h"
#include "libdesktop/ui/table_headings.h"

class review_list;
class view_controls_host;
class view_command_status;
using view_controls_host_ptr = std::unique_ptr<view_controls_host>;

struct view_operation_result
{
	std::string name;
	item_status status = item_status::cancel;
};

// One named CollisionPolicy control (docs/design.md) shared by every destination-writing
// operation so the vocabulary, ordering and behavior are identical everywhere.
// Storage for the radio flags is owned by the callbacks held by the returned element.
// A prompt raised because collisions were already found offers only the choices that resolve one:
// Block run would repeat the Cancel button beside it, and Skip is not always expressible.
inline view_element_ptr create_collision_policy_control(ui::frame& frame, collision_policy& value,
                                                        std::function<void()> changed,
                                                        const bool allow_auto_rename = true,
                                                        const bool allow_block_and_skip = true)
{
	struct policy_flags
	{
		bool block_run = false;
		bool skip = false;
		bool replace = false;
		bool auto_rename = false;
	};

	const auto flags = std::make_shared<policy_flags>();

	// Auto-rename is not offered by every operation; fall back rather than leave nothing selected.
	if (!allow_auto_rename && value == collision_policy::auto_rename) value = collision_policy::skip;
	if (!allow_block_and_skip && (value == collision_policy::block_run || value == collision_policy::skip))
		value = allow_auto_rename ? collision_policy::auto_rename : collision_policy::replace;

	flags->block_run = value == collision_policy::block_run;
	flags->skip = value == collision_policy::skip;
	flags->replace = value == collision_policy::replace;
	flags->auto_rename = value == collision_policy::auto_rename;

	auto group = std::make_unique<ui::group_control>();
	group->add(std::make_unique<text_element>(tt.collision_policy_label));

	auto apply = [flags, &value, allow_block_and_skip, changed = std::move(changed)](const bool)
	{
		if (flags->skip) value = collision_policy::skip;
		else if (flags->replace) value = collision_policy::replace;
		else if (flags->auto_rename) value = collision_policy::auto_rename;
		// Nothing selected can only mean Block run where it is offered; where it is not, the safe
		// default stands rather than a policy the prompt never showed.
		else value = allow_block_and_skip ? collision_policy::block_run : collision_policy::auto_rename;

		if (changed) changed();
	};

	if (allow_block_and_skip)
	{
		group->add(std::make_unique<ui::check_control>(frame, tt.collision_block, flags->block_run, true, false, apply,
		                                               radio_group_collision));
		group->add(std::make_unique<ui::check_control>(frame, tt.collision_skip, flags->skip, true, false, apply,
		                                               radio_group_collision));
	}

	if (allow_auto_rename)
	{
		group->add(std::make_unique<ui::check_control>(frame, tt.collision_rename, flags->auto_rename, true, false,
		                                               apply, radio_group_collision));
	}

	group->add(std::make_unique<ui::check_control>(frame, tt.collision_replace, flags->replace, true, false, apply,
	                                               radio_group_collision));
	return group;
}

class review_list : public view_base
{
protected:
	using this_type = review_list;

	view_state& _state;
	ui::element_host& _host;
	sizei _extent;
	view_scroller _scroller;

	progress_state _progress;
	bool _showing_results = false;
	bool _refresh_requested = false;
	size_t _processing_generation = 0;
	std::shared_ptr<std::atomic_int> _processing_cancel;

	// The status line the frame's status bar shows: what the plan would do while it is reviewed, what
	// the run did after.
	std::string _status;

	// The most columns a review shows, and the Status column a finished run adds after them.
	static constexpr int max_col_count = 5;
	// The review's columns; a finished run shows one more (column_count).
	int col_count = 4;
	int coll_offset = 0;
	int col_widths[max_col_count] = {};

	// The headings over the columns, the band they are drawn in and each one's cell in it, and what the rows are
	// sorted by: drawn and answered as every headed table's are.
	std::vector<ui::table_heading> _headings;
	std::vector<ui::table_heading_cell> _heading_cells;
	recti _band_bounds;
	ui::table_sort _sort;
	int _pressed_heading = -1;

	// A divider resizes the column before it, as in a file browser's details view. A column dragged
	// to a width keeps it, in unscaled units so a change of DPI does too, until the view is opened
	// again; zero is a column that sizes to its content. The last column has no divider after it: it
	// takes whatever width the others leave.
	ui::table_layout::columns _table_columns;
	// What each column's content asks for before any shrinking to fit, which is what a double-click
	// on the divider after it fits the column to.
	int _content_col_widths[max_col_count] = {};
	// Where the divider after each column but the last can be grabbed: across the header band.
	recti _col_divider_bounds[max_col_count - 1];
	int _min_col_width = 0;
	int _cx_col_avail = 0;
	int _divider_active = -1;

	// The column headers are painted over the top of the scroller, so the rows they cover are inside
	// the scroller but not visible. Text metrics are only available during layout, so the header
	// height is held here for the scroll that has to clear it.
	int _band_height = 0;
	int _band_margin = 0;
	// From one row's top to the next one's.
	int _row_step = 0;

	friend class ui::scroll_controller;
	friend class review_row_controller;

public:
	struct row_element final : view_element
	{
		review_list& _view;
		std::string _text[max_col_count];
		// What orders the row by a column whose text does not sort as it should - an action's rank, a count, a
		// date. A column the review gives keys sorts by them alone, rows without one last; any other by its text.
		ui::table_sort_key _keys[max_col_count];
		icon_index _icons[max_col_count] = {};
		core::color32 _text_color[max_col_count] = {};
		// Drawn on the shade every other row is.
		bool _striped = false;
		// Picked out, and under the pointer: the review's own selection, which Copy takes, and its hover.
		bool _selected = false;
		bool _hovered = false;
		// This row's index into whatever vector the run reports against - the plan for the batch views,
		// the dense work list for the others - or -1 when the run never reports this row at all. The
		// header sort reorders _rows while the run stays in plan order, so display position is not an
		// identity and nothing may index the run by it.
		int _work_index = -1;
		// Where the run's report of this row comes among the rest: every task builds its rows in the
		// order its run reports them, so review_rows numbers them as they are built. It is the review's
		// own order too, which a third click on a heading puts the rows back in.
		int _result_index = -1;

		// Each cell's text as last drawn, fitted to its column, with the text and width it was fitted to: a row
		// redrawn as the list scrolls measures nothing until one of them changes.
		struct fitted_cell
		{
			std::string source;
			int width = -1;
			std::string text;
		};

		mutable fitted_cell _fitted[max_col_count];

		row_element(review_list& view) noexcept : view_element(view_element_style::can_invoke), _view(view) {}

		std::string_view fitted_text(render::measure_context& mc, const int col, const int width) const
		{
			auto& cell = _fitted[col];

			if (cell.width != width || cell.source != _text[col])
			{
				cell.source = _text[col];
				cell.width = width;
				cell.text = ui::table_layout::fit_text(mc, _text[col], width);
			}

			return cell.text;
		}

		void render(render::draw_context& dc, const pointi element_offset) const override
		{
			const auto logical_bounds = bounds.offset(element_offset);
			if (!dc.clip_bounds().intersects(logical_bounds)) return;

			if (_striped) ui::table_layout::draw_row_stripe(dc, logical_bounds);

			if (_selected || _hovered)
			{
				const auto fill = _selected ? ui::selection_fill(_view._view_has_focus, _hovered) : ui::hover_fill();
				dc.draw_rounded_rect(logical_bounds, fill.aa(dc.colors.alpha), dc.padding1);
			}

			dc.draw_rect(logical_bounds, background_color);

			auto x = logical_bounds.left + _view.coll_offset;

			for (int i = 0; i < _view.column_count(); i++)
			{
				const auto text_color = core::color(_text_color[i] != 0 ? _text_color[i] : dc.colors.foreground,
				                                    dc.colors.alpha);
				const recti cell_bounds(x, logical_bounds.top, x + _view.col_widths[i], logical_bounds.bottom);
				if (_icons[i] != icon_index::none)
				{
					xdraw_icon(dc, _icons[i], cell_bounds, text_color, {});
				}
				else
				{
					dc.draw_text(fitted_text(dc, i, cell_bounds.width()), cell_bounds, render::font_face::dialog,
					             render::text_style::single_line, text_color, {});
				}
				x += _view.col_widths[i] + dc.padding2;
			}
		}

		sizei measure(render::measure_context& mc, int width_limit) const override
		{
			const auto row_height = mc.text_line_height(render::font_face::dialog) + mc.padding2;
			return {width_limit, row_height};
		}

		void dispatch_event(const view_element_event& /*event*/) override {}

		view_controller_ptr controller_from_location(ui::element_host& host, const pointi loc,
		                                             const pointi element_offset, hit_test_context& ctx) override
		{
			return default_controller_from_location(*this, host, loc, element_offset, ctx);
		}
	};

	using row_element_ptr = std::shared_ptr<row_element>;
	std::vector<row_element_ptr> _rows;

	// The row currently being processed, held rather than indexed: sort() reorders _rows and a
	// refresh replaces them, either of which would leave a stored position pointing at another row
	// and strand the highlight on the one it left behind.
	row_element_ptr _active_row;

	// The rows picked out, to copy, and where the keyboard is among them, by the rules every list is selected by.
	ui::list_selection<row_element_ptr> _selection;
	row_element_ptr _hover_row;
	// The panel of the view's controls beside it, which the view makes again as it needs (each view's controls()).
	std::unique_ptr<view_controls_host> _panel;
	// What a run reports, and what its workers hand back, reaches the view only while it lives.
	platform::ui_scope _scope;

	review_list(view_state& state, ui::element_host& host);

	~review_list() override;

	view_controls_host* panel() override { return _panel.get(); }

	progress_state progress() const override { return _progress; }

	std::string_view status() override { return _status; }

	// A completed run keeps its results through the file notifications its own writes raise. Refresh
	// is the user asking to re-plan, so it is honoured even then; both arrive as the same invalidation,
	// which is why the request is remembered here rather than read from the flag.
	void reload() override { _refresh_requested = true; }

	void refresh_from_source() override
	{
		if (std::exchange(_refresh_requested, false) || !showing_results()) refresh();
	}

	void begin_processing(const size_t total)
	{
		// A run still going belongs to whatever this one replaces - an Analyze restarted by Refresh,
		// say. Its worker reads the source it was given, so bumping that is what stops it; swapping
		// in a new source alone let it scan on to an answer nobody would publish.
		if (_processing_cancel) ++(*_processing_cancel);
		++_processing_generation;
		_processing_cancel = std::make_shared<std::atomic_int>();
		_progress = {true, 0, static_cast<int64_t>(total)};
		_active_row.reset();
		_showing_results = false;
		_state.invalidate_view(view_invalid::view_redraw | view_invalid::status | view_invalid::command_state |
		                       view_invalid::app_layout);
	}

	size_t processing_generation() const { return _processing_generation; }
	bool is_processing_generation(const size_t generation) const { return generation == _processing_generation; }
	std::shared_ptr<std::atomic_int> processing_cancel_source() const { return _processing_cancel; }

	// The status line a finished run leaves: what it did (the result counts), then why some rows did
	// nothing (the run's own message) - a partial run needs both. A run that reports neither leaves
	// the status the review showed.
	static std::string conclude_run(std::string summary, std::string message, std::string review_status)
	{
		if (summary.empty()) return message.empty() ? std::move(review_status) : std::move(message);
		if (message.empty()) return summary;
		return summary + "  " + message;
	}

	// The status a run reports through. Progress highlights the row being worked on; completion
	// swaps the reviewed rows for the results and concludes the status line from them. Both are
	// ignored once the view has moved past `generation`, or has gone. The caller reads the generation and the
	// cancel source straight after begin_processing: anything run in between can pump messages, and
	// a view abandoned there must not have its next state mistaken for this run's. `hold` lives
	// until the run reports back - the file handles a run detaches stay detached until then.
	static std::shared_ptr<view_command_status> make_run_status(review_list& view, size_t generation,
	                                                            std::shared_ptr<std::atomic_int> cancel_source,
	                                                            std::string review_status,
	                                                            std::shared_ptr<void> hold = {});

	void processing_item(const size_t row_index, const size_t work_position)
	{
		if (!_progress.active || row_index >= _rows.size()) return;

		if (_active_row) _active_row->background_color = {};

		const auto& row = _rows[row_index];
		_active_row = row;
		_progress.position = static_cast<int64_t>(work_position);
		row->background_color = core::color(ui::style::colors.important_background, 1.0f);

		const auto client_height = _scroller.client_bounds().height();
		auto reserve_top = _band_height + _band_margin;

		// A view too short to hold the row below the headers has no range left to place it in, so it
		// falls back to the whole client rather than refusing to move.
		if (reserve_top + row->bounds.height() > client_height)
		{
			reserve_top = 0;
		}

		const auto visible_top = _scroller.scroll_offset().y + reserve_top;
		const auto visible_bottom = _scroller.scroll_offset().y + client_height;

		if (row->bounds.top < visible_top)
		{
			_scroller.scroll_offset(_host, 0, row->bounds.top - reserve_top);
		}
		else if (row->bounds.bottom > visible_bottom)
		{
			_scroller.scroll_offset(_host, 0, row->bounds.bottom - client_height);
		}

		_state.invalidate_view(view_invalid::view_redraw | view_invalid::status);
	}

	// Resolving a work index against the rows rather than indexing them: the header sort is offered
	// throughout the review, so by the time the run reports progress the display order and the plan
	// order need not agree. Takes a projection so the rows are scanned in place.
	template <typename work_index_at>
	static int row_for_work_index(const size_t row_count, const size_t work_index, work_index_at&& at)
	{
		if (work_index > static_cast<size_t>(std::numeric_limits<int>::max())) return -1;
		const auto wanted = static_cast<int>(work_index);

		// Every view builds its rows in work order, so until the user sorts, the row is where the
		// index says. Without this the batch views scan the whole list once per item, and they queue
		// a progress callback per item rather than coalescing - quadratic on a large selection.
		if (work_index < row_count && at(work_index) == wanted) return static_cast<int>(work_index);

		for (size_t row_index = 0; row_index < row_count; ++row_index)
		{
			if (at(row_index) == wanted) return static_cast<int>(row_index);
		}

		return -1;
	}

	void processing_work_item(const size_t work_index, const size_t work_position)
	{
		const auto row_index = row_for_work_index(_rows.size(), work_index,
		                                          [this](const size_t i) { return _rows[i]->_work_index; });
		if (row_index < 0) return;

		processing_item(static_cast<size_t>(row_index), work_position);
	}

	void processing_work_item(const size_t work_index) { processing_work_item(work_index, work_index + 1); }

	void end_processing()
	{
		if (_active_row) _active_row->background_color = {};

		_active_row.reset();
		_progress = {};
		_state.invalidate_view(view_invalid::view_redraw | view_invalid::status | view_invalid::command_state |
		                       view_invalid::app_layout);
	}

	// One sentence for a finished run, whatever view drew the rows: counts first, then the classes
	// of row that did nothing, so a partial run is never read as a whole one.
	static std::string format_operation_summary(const std::vector<view_operation_result>& results)
	{
		size_t succeeded = 0;
		size_t failed = 0;
		size_t skipped = 0;
		size_t canceled = 0;
		std::string first_succeeded;
		std::string first_failed;
		std::string first_skipped;
		std::string first_canceled;

		for (const auto& result : results)
		{
			switch (result.status)
			{
			case item_status::success:
				if (first_succeeded.empty()) first_succeeded = result.name;
				++succeeded;
				break;
			case item_status::fail:
				if (first_failed.empty()) first_failed = result.name;
				++failed;
				break;
			case item_status::ignore:
				if (first_skipped.empty()) first_skipped = result.name;
				++skipped;
				break;
			case item_status::cancel:
				if (first_canceled.empty()) first_canceled = result.name;
				++canceled;
				break;
			}
		}

		const auto total = static_cast<int64_t>(results.size());
		std::string summary;
		const auto append = [&summary](const std::string& text)
		{
			if (!summary.empty()) summary += " ";
			summary += text;
		};
		if (succeeded > 0) append(format_plural_text(tt.processed_fmt, first_succeeded, succeeded, {}, total));
		if (failed > 0) append(format_plural_text(tt.failed_items_fmt, first_failed, failed, {}, total));
		if (skipped > 0) append(format_plural_text(tt.ignored_fmt, first_skipped, skipped, {}, total));
		if (canceled > 0) append(format_plural_text(tt.canceled_items_fmt, first_canceled, canceled, {}, total));
		return summary;
	}

	// True while the rows describe a finished run rather than a plan waiting to be run.
	bool showing_results() const { return _showing_results; }

	// The reviewed rows, given in the order the run will report them - every task builds its rows in the
	// order its run takes them - so what the run reports lands on the row it describes however the list is
	// sorted meanwhile. New rows arrive in the order the user sorted the last ones by, and nothing is picked out.
	void review_rows(std::vector<row_element_ptr> rows)
	{
		for (size_t i = 0; i < rows.size(); ++i) rows[i]->_result_index = static_cast<int>(i);
		_rows = std::move(rows);
		_selection.clear();
		_hover_row.reset();
		apply_sort();
	}

	// A finished run keeps every row and column of the review it ran, and adds a Status column saying what
	// it did to each row: statuses[i] for the row reported i-th. A row the run never reached was not run,
	// and a row that did nothing is dimmed, so what changed stands out.
	void show_results(const std::vector<item_status>& statuses)
	{
		const auto success_color = ui::style::tone_text(ui::style::tone::succeeded);
		const auto fail_color = ui::style::tone_text(ui::style::tone::failed);
		const auto muted_color = ui::style::tone_text(ui::style::tone::muted);
		const auto status_col = col_count;

		for (const auto& row : _rows)
		{
			const auto index = row->_result_index;
			const auto status = index >= 0 && static_cast<size_t>(index) < statuses.size()
			                        ? statuses[static_cast<size_t>(index)]
			                        : item_status::cancel;
			auto& text = row->_text[status_col];
			auto& color = row->_text_color[status_col];
			row->_icons[status_col] = icon_index::none;

			switch (status)
			{
			case item_status::success:
				text = std::string(tt.result_success.sv());
				color = success_color;
				break;
			case item_status::fail:
				text = std::string(tt.result_failed.sv());
				color = fail_color;
				break;
			case item_status::ignore:
				text = std::string(tt.result_skipped.sv());
				color = muted_color;
				break;
			case item_status::cancel:
				text = std::string(tt.result_not_run.sv());
				color = muted_color;
				break;
			}

			if (status == item_status::ignore || status == item_status::cancel)
			{
				for (int i = 0; i < col_count; ++i) row->_text_color[i] = muted_color;
			}
		}

		_showing_results = true;
		_state.invalidate_view(view_invalid::view_layout | view_invalid::controller | view_invalid::status |
		                       view_invalid::command_state);
	}

	// The results a run reports through view_command_status, one per row in the order it built them. Answers
	// the summary that concludes the run.
	std::string show_results(const std::vector<view_operation_result>& results)
	{
		std::vector<item_status> statuses;
		statuses.reserve(results.size());
		for (const auto& result : results) statuses.emplace_back(result.status);
		show_results(statuses);
		return format_operation_summary(results);
	}

	bool cancel_processing()
	{
		if (!_progress.active) return false;
		if (_processing_cancel) ++(*_processing_cancel);
		return true;
	}

	// Everything queued before this point belongs to a view that is no longer on screen. Bumping the
	// generation is what makes their completion callbacks no-ops: without it, an analysis still
	// running when the user switched away published on its return and restored a runnable plan built
	// from a selection the view had already let go of.
	void abandon_processing()
	{
		++_processing_generation;
		if (_processing_cancel) ++(*_processing_cancel);
		_progress = {};
		_active_row.reset();
	}

	void cancel_operation() override { cancel_processing(); }

	// Close always exits. When a task is running, state what will stop and let the user choose.
	// Returns true when the view should exit.
	bool confirm_exit_while_processing(const std::string_view operation_title)
	{
		if (!_progress.active) return true;

		const auto dlg = make_dlg(_host.owner());

		std::vector<view_element_ptr> controls;
		controls.emplace_back(set_margin(
			std::make_unique<ui::title_control2>(dlg->frame(), icon_index::question, tt.cancel_operation_title,
		                                         str_format(tt.cancel_operation_fmt.sv(), operation_title))));
		controls.emplace_back(std::make_unique<divider_element>());
		controls.emplace_back(
			std::make_unique<ui::ok_cancel_control>(dlg->frame(), tt.button_cancel_operation, tt.button_keep_running));

		if (dlg->show_modal(std::move(controls), {44}, {33}) != ui::close_result::ok) return false;

		cancel_processing();
		return true;
	}

	bool can_exit() override { return !_progress.active; }

	bool confirm_exit() override { return confirm_exit_while_processing(operation_name()); }

	void activate(const sizei extent) override
	{
		_extent = extent;
		_state.stop();

		// Each use of the task starts from columns that fit what it lists, in the review's own order.
		_table_columns.reset();
		_sort = {};
	}

	// What the rows are sorted by, which the heading over it shows.
	ui::table_sort current_sort() const { return _sort; }

	// A click on the heading over a column: the first sorts the rows by it its own way, the second the other way and
	// the third puts them back in the review's own order. A heading over arrows alone sorts nothing.
	void click_heading(const int col)
	{
		if (col < 0 || col >= static_cast<int>(_headings.size()) || !_headings[col].sortable) return;
		sort(ui::next_table_sort(_sort, col, _headings[col].default_ascending));
	}

	void sort(const ui::table_sort by)
	{
		_sort = by;
		apply_sort();
		_state.invalidate_view(view_invalid::controller | view_invalid::view_layout);
	}

	// Orders the rows by the sort: by each row's key for the column where the review gives the column keys, and by
	// each row's text where it does not, with rows that have nothing after the rest either way; with no sort, in the
	// order the review built them.
	void apply_sort()
	{
		const auto column = _sort.column;

		if (column < 0 || column >= column_count())
		{
			_sort = {};
			std::ranges::stable_sort(_rows, {}, &row_element::_result_index);
			return;
		}

		const auto keyed_column = std::ranges::any_of(_rows, [column](const auto& row)
		{ return !row->_keys[column].empty(); });
		std::vector<std::pair<ui::table_sort_key, row_element_ptr>> keyed;
		keyed.reserve(_rows.size());

		for (const auto& row : _rows)
		{
			const auto& text = row->_text[column];
			auto key = keyed_column ? row->_keys[column]
			                        : (text.empty() ? ui::table_sort_key{} : ui::table_sort_key(text));
			keyed.emplace_back(std::move(key), row);
		}

		const auto ascending = _sort.ascending;
		std::ranges::stable_sort(keyed, [ascending](const auto& left, const auto& right)
		{ return ui::table_sorts_before(&left.first, &right.first, ascending); });
		for (size_t i = 0; i < keyed.size(); ++i) _rows[i] = std::move(keyed[i].second);
	}

	void layout(render::measure_context& mc, const sizei extent) override
	{
		_extent = extent;

		const auto columns = column_count();
		const auto titles = column_titles();
		const recti scroll_bounds{_extent.cx - mc.scroll_width, 0, _extent.cx, _extent.cy};
		const recti client_bounds{0, 0, std::max(0, _extent.cx - mc.scroll_width), _extent.cy};

		const auto line_height = mc.text_line_height(render::font_face::dialog);
		_band_margin = line_height;
		_band_height = line_height + mc.padding2 * 2;
		_band_bounds = recti(client_bounds.left, 0, client_bounds.right, _band_height);

		// A heading over arrows alone names nothing and sorts nothing.
		_headings.clear();

		for (int i = 0; i < columns; i++)
		{
			const auto title = titles[i].sv();
			_headings.push_back({std::string(title), false, !title.empty(), column_first_ascending(i)});
		}

		auto y_max = 0;
		std::string_view longest_text[max_col_count];
		bool has_icon[max_col_count] = {};

		bool odd_row = false;

		for (int i = 0; i < columns; i++)
		{
			longest_text[i] = titles[i].sv();
		}

		if (!_rows.empty())
		{
			const auto row_height = mc.text_line_height(render::font_face::dialog) + mc.padding2;
			auto y = row_height + mc.padding2 * 2;
			_row_step = row_height + mc.padding1;

			for (const auto& r : _rows)
			{
				r->bounds.set(client_bounds.left, y, client_bounds.right, y + row_height);
				y += _row_step;

				for (int i = 0; i < columns; i++)
				{
					const std::string_view text = r->_text[i];
					if (text.size() > longest_text[i].size()) longest_text[i] = text;
					has_icon[i] = has_icon[i] || r->_icons[i] != icon_index::none;
				}

				r->_striped = odd_row;
				odd_row = !odd_row;
			}

			y_max = y + mc.padding2;
		}

		_min_col_width = std::max(mc.icon_cxy + mc.padding2, core::round(32 * mc.scale_factor));
		// The table starts a margin in from the view's left edge however little it holds - never centred in
		// the view - so its text does not run up against the window's frame, and runs to the right edge half a
		// gap in, with a gap between each column and the next.
		coll_offset = mc.padding2 * 2;
		_cx_col_avail = std::max(0,
		                         client_bounds.width() - coll_offset - (columns - 1) * mc.padding2 - mc.padding2 / 2);

		for (int i = 0; i < columns; i++)
		{
			auto content_width = mc.measure_text(longest_text[i], render::font_face::dialog,
			                                     render::text_style::single_line, client_bounds.width())
			                         .cx +
			                     mc.padding2;
			if (has_icon[i]) content_width = std::max(content_width, mc.icon_cxy + mc.padding2);
			_content_col_widths[i] = content_width;
		}
		const std::array<uint8_t, max_col_count> fixed{1};
		_table_columns.layout(std::span(_content_col_widths, columns), _cx_col_avail, _min_col_width, mc.scale_factor,
		                      true, std::span(fixed).first(columns));
		std::ranges::copy(_table_columns.widths(), col_widths);

		// Each divider sits in the middle of the gap between two columns, a grip either side of it.
		const auto grip = std::max(mc.padding2 / 2, core::round(4 * mc.scale_factor));
		auto column_x = coll_offset;

		for (int i = 0; i < max_col_count - 1; i++)
		{
			_col_divider_bounds[i] = {};
			if (i >= columns - 1) continue;

			column_x += col_widths[i] + mc.padding2;
			const auto divider_x = column_x - mc.padding2 / 2;
			_col_divider_bounds[i] = recti(divider_x - grip, 0, divider_x + grip, _band_height);
		}

		// Each heading's cell reaches halfway across the gap either side of its column, the first to the band's left
		// edge and the last to its right; its title stands where the column's values do.
		_heading_cells.clear();
		column_x = coll_offset;

		for (int i = 0; i < columns; i++)
		{
			const auto left = i == 0 ? _band_bounds.left : column_x - mc.padding2 / 2;
			const auto right = i + 1 == columns ? _band_bounds.right : column_x + col_widths[i] + mc.padding2 / 2;
			_heading_cells.push_back(
				{recti(left, 0, right, _band_height), recti(column_x, 0, column_x + col_widths[i], _band_height)});
			column_x += col_widths[i] + mc.padding2;
		}

		_scroller.layout({client_bounds.width(), y_max}, client_bounds, scroll_bounds);
		_host.frame().invalidate();
	}

	bool is_user_sized(const int col) const { return _table_columns.user_sized(col); }

	// How many of the titled columns the list lays out and draws: the review's, and the Status a finished
	// run adds after them.
	int column_count() const { return col_count + (_showing_results ? 1 : 0); }

	// The headings over the columns column_count counts.
	std::array<text_t, max_col_count> column_titles()
	{
		auto titles = col_titles();
		if (_showing_results) titles[col_count] = tt.status;
		return titles;
	}

	// What a resize can be taken back to: every column's width.
	struct column_sizes
	{
		ui::table_layout::columns::sizes widths;
	};

	column_sizes current_column_sizes() const { return {_table_columns.user_sizes()}; }

	void restore_column_sizes(const column_sizes& sizes)
	{
		_table_columns.restore(sizes.widths);
		_state.invalidate_view(view_invalid::view_layout);
	}

	// The widest a column can be: the room the columns have, less the columns before it and those
	// after it the user sized, less the narrowest the others after it shrink to.
	int max_col_width(const int col) const { return _table_columns.maximum(col); }

	// Sizes one column, as a drag on the divider after it asks. Every column before this one is held as
	// it is on screen, shrunk to fit or not, so the divider stays under the pointer, and this one goes no
	// narrower than a column can and no wider than the columns after it leave room for. The last column
	// takes up what it gives back, and makes the room it takes.
	void resize_column(const int col, const int width)
	{
		if (_table_columns.resize(col, width)) _state.invalidate_view(view_invalid::view_layout);
	}

	// Fits a column to its content, as far as the columns after it can make room.
	void fit_column(const int col)
	{
		if (_table_columns.fit(col)) _state.invalidate_view(view_invalid::view_layout);
	}

	void deactivate() override {}

	view_controller_ptr controller_from_location(ui::element_host& host, pointi loc, hit_test_context& ctx) override;

	// The row under a point in the view, if any: none over the headings, between rows or past the last.
	row_element_ptr row_at(const pointi loc) const
	{
		if (loc.y < _band_height) return {};
		const auto at = loc + _scroller.scroll_offset();
		const auto found = std::ranges::find_if(_rows, [at](const auto& row) { return row->bounds.contains(at); });
		return found == _rows.end() ? row_element_ptr{} : *found;
	}

	// The headings, drawn as every headed table's are, over an opaque band since the rows scroll under it.
	void render_headings(render::draw_context& dc) const
	{
		dc.draw_rect(_band_bounds, core::color(dc.colors.background, dc.colors.alpha));
		const std::span<const recti> dividers(_col_divider_bounds,
		                                      static_cast<size_t>(std::max(0, column_count() - 1)));
		ui::draw_table_headings(dc, _band_bounds, _headings, _heading_cells, dividers, _sort, _pressed_heading,
		                        _divider_active);
	}

	void render(render::draw_context& rc, view_controller* /*controller*/) override
	{
		const auto offset = -_scroller.scroll_offset();

		if (!_rows.empty())
		{
			for (const auto& i : _rows)
			{
				i->render(rc, offset);
			}

			render_headings(rc);
			_scroller.draw_scroll(rc);
		}
		else
		{
			// An open-ended run has no rows to show yet, so the work area says what it is doing rather
			// than standing blank or claiming to be empty; the status bar says it as well.
			const auto running = _progress.active && _progress.total == 0;
			const std::string_view message = running ? status() : empty_message().sv();

			if (!message.empty())
			{
				ui::draw_empty_message(rc, recti(_extent).inflate(-rc.padding2 * 2), message);
			}
		}
	}

	bool mouse_wheel(const pointi /*loc*/, const platform::wheel_notch notch) override
	{
		if (!notch.is_vertical()) return false;
		_scroller.offset(_host, 0, -notch.delta);
		_state.invalidate_view(view_invalid::controller);
		return _scroller.can_scroll();
	}

	// The keys while the review has the keyboard, as any list's: the arrows move the cursor a row, Page Up and Page
	// Down by what shows under the headings, and Home and End to either end, picking out the row it reaches - Shift
	// extending what is picked out, Ctrl moving the cursor alone. Ctrl+Space picks out the row the cursor is on or
	// puts it back, Ctrl+A picks out every row, and Ctrl+C copies those picked out. Anything else is the window's.
	bool key_down(const platform::key key, const platform::key_state keys) override
	{
		if (keys.alt || _rows.empty() || _progress.active) return false;

		if (keys.primary() && !keys.shift)
		{
			if (key == platform::key::c) return copy_rows();

			if (key == platform::key::a)
			{
				_selection.select_all(_rows);
				selection_changed();
				return true;
			}

			if (key == platform::key::space)
			{
				_selection.toggle_cursor();
				selection_changed();
				return true;
			}
		}

		const auto page = std::max(1, (_scroller.client_bounds().height() - _band_height) / std::max(1, _row_step) - 1);
		const auto to = ui::step_list_cursor(cursor_index(), static_cast<int>(_rows.size()), key, page, false);
		if (to < 0) return false;

		const auto& row = _rows[static_cast<size_t>(to)];
		_selection.move_to(row, keys.primary(), keys.shift, _rows);
		selection_changed();
		scroll_to_row(row);
		return true;
	}

	// A press on a row picks it out as a click does in any list: alone, toggled with Ctrl, or as the range from the
	// anchor with Shift, which Ctrl adds to what is picked out already.
	void click_row(const row_element_ptr& row, const bool control, const bool shift)
	{
		_selection.click(row, control, shift, _rows);
		selection_changed();
	}

	void hover_row(const row_element_ptr& row)
	{
		if (_hover_row == row) return;
		if (_hover_row) _hover_row->_hovered = false;
		_hover_row = row;
		if (_hover_row) _hover_row->_hovered = true;
		_state.invalidate_view(view_invalid::view_redraw);
	}

	void selection_changed()
	{
		for (const auto& row : _rows) row->_selected = _selection.is_selected(row);
		_state.invalidate_view(view_invalid::view_redraw);
	}

	int cursor_index() const
	{
		const auto& cursor = _selection.cursor();
		if (!cursor) return -1;
		const auto found = std::ranges::find(_rows, *cursor);
		return found == _rows.end() ? -1 : static_cast<int>(found - _rows.begin());
	}

	// Scrolls so the row shows clear of the headings, the first row as far up as the list goes.
	void scroll_to_row(const row_element_ptr& row)
	{
		if (_rows.empty()) return;
		const auto above = _rows.front()->bounds.top;
		const auto client_height = _scroller.client_bounds().height();
		const auto y = _scroller.scroll_offset().y;

		if (row->bounds.top - above < y) _scroller.scroll_offset(_host, 0, row->bounds.top - above);
		else if (row->bounds.bottom > y + client_height)
			_scroller.scroll_offset(_host, 0, row->bounds.bottom - client_height);

		_state.invalidate_view(view_invalid::controller);
	}

	// The rows picked out, as text: a line a row in the order shown, its columns' text parted by tabs - the columns of
	// arrows left out - so it pastes into a spreadsheet a cell at a time.
	std::string selected_rows_text() const
	{
		std::string text;
		const auto columns = column_count();

		for (const auto& row : _selection.selected_in(_rows))
		{
			std::string line;
			auto first = true;

			for (int c = 0; c < columns; ++c)
			{
				if (c < static_cast<int>(_headings.size()) && _headings[c].title.empty()) continue;
				if (!first) line += '\t';
				line += row->_text[c];
				first = false;
			}

			if (!text.empty()) text += "\r\n";
			text += line;
		}

		return text;
	}

	bool copy_rows() const
	{
		const auto text = selected_rows_text();
		if (text.empty()) return false;
		platform::set_clipboard(text);
		return true;
	}

	// The ring goes round the row the cursor is on.
	recti keyboard_bounds() const override
	{
		const auto at = cursor_index();
		return at < 0 ? recti{} : _rows[static_cast<size_t>(at)]->bounds.offset(-_scroller.scroll_offset());
	}

	// Escape lets go of the rows picked out before it closes the task.
	bool escape() override
	{
		if (_selection.empty() && !_selection.cursor()) return false;
		_selection.clear();
		selection_changed();
		return true;
	}

	// What is picked out is drawn as any list's selection is, dimmer while the keyboard is elsewhere.
	void focus(const bool has_focus) override
	{
		view_base::focus(has_focus);
		_state.invalidate_view(view_invalid::view_redraw);
	}

	virtual text_t empty_message() { return {}; }

	virtual std::array<text_t, max_col_count> col_titles()
	{
		return std::array<text_t, max_col_count>{text_t{}, text_t{}, text_t{}, text_t{}};
	};

	// The way a first click on a column's heading sorts it: names from the start, a date or a count latest or largest
	// first.
	virtual bool column_first_ascending(const int /*col*/) const { return true; }
};

class view_command_status final : public df::status_i
{
	struct progress_state
	{
		core::mutex mutex;
		_Guarded_by_(mutex) size_t pending_position = 0;
		_Guarded_by_(mutex) bool callback_pending = false;
		std::function<void(size_t)> started;
	};

	async_strategy& _async;
	std::shared_ptr<std::atomic_int> _cancel_source;
	int _cancel_version = 0;
	std::shared_ptr<progress_state> _progress;
	std::function<void(std::string, std::vector<view_operation_result>)> _completed;
	std::atomic_size_t _position = 0;
	std::atomic_bool _has_failures = false;
	std::atomic_bool _is_complete = false;
	core::mutex _results_mutex;
	_Guarded_by_(_results_mutex) std::vector<view_operation_result> _results;

public:
	view_command_status(async_strategy& async, std::shared_ptr<std::atomic_int> cancel_source,
	                    std::function<void(size_t)> started,
	                    std::function<void(std::string, std::vector<view_operation_result>)> completed) :
		_async(async), _cancel_source(std::move(cancel_source)),
		_cancel_version(_cancel_source ? _cancel_source->load() : 0), _progress(std::make_shared<progress_state>()),
		_completed(std::move(completed))
	{
		_progress->started = std::move(started);
	}

	void start_item(std::string_view) override
	{
		const auto position = _position.fetch_add(1);
		auto queue_callback = false;
		{
			core::exclusive_lock lock(_progress->mutex);
			_progress->pending_position = position;
			if (!_progress->callback_pending)
			{
				_progress->callback_pending = true;
				queue_callback = true;
			}
		}

		if (queue_callback)
		{
			_async.queue_ui([progress = _progress]
			{
				size_t pos;
				{
					core::exclusive_lock lock(progress->mutex);
					pos = progress->pending_position;
					progress->callback_pending = false;
				}
				if (progress->started) progress->started(pos);
			});
		}
	}

	void end_item(const std::string_view name, const item_status status) override
	{
		if (status == item_status::fail) _has_failures = true;
		core::exclusive_lock lock(_results_mutex);
		_results.emplace_back(std::string(name), status);
	}

	bool has_failures() const override { return _has_failures; }

	bool is_canceled() const override { return _cancel_source && _cancel_source->load() != _cancel_version; }

	void abort(const std::string_view message) override { finish(std::string(message)); }
	void complete(const std::string_view message = {}) override { finish(std::string(message)); }
	void show_errors() override { finish({}); }
	void show_message(const std::string_view message) override { finish(std::string(message)); }

	void message(std::string_view, int64_t, int64_t) override {}

	void wait_for_complete() const override {}

private:
	void finish(std::string message)
	{
		if (_is_complete.exchange(true)) return;
		std::vector<view_operation_result> results;
		{
			core::exclusive_lock lock(_results_mutex);
			results = std::move(_results);
		}
		_async.queue_ui([completed = _completed, message = std::move(message), results = std::move(results)]() mutable
		{
			if (completed) completed(std::move(message), std::move(results));
		});
	}
};

inline std::shared_ptr<view_command_status> review_list::make_run_status(review_list& view, const size_t generation,
                                                                         std::shared_ptr<std::atomic_int> cancel_source,
                                                                         std::string review_status,
                                                                         std::shared_ptr<void> hold)
{
	return std::make_shared<view_command_status>(view._state._async, std::move(cancel_source),
	                                             view._scope.guard(
													 [&view, generation](const size_t index)
	{
		if (view.is_processing_generation(generation)) view.processing_work_item(index);
	}),
	                                             view._scope.guard(
													 [&view, generation, review_status = std::move(review_status),
	                                                  hold = std::move(
														  hold)](std::string message,
	                                                             const std::vector<view_operation_result>& results)
	{
		if (!view.is_processing_generation(generation)) return;
		view.end_processing();
		view._status = conclude_run(view.show_results(results), std::move(message), review_status);
		view._state.invalidate_view(view_invalid::status | view_invalid::command_state);
	}));
}

// The panel of a task view's controls: a column of elements beside the view, drawn in the frame the view is drawn in
// and scrolled on its own. The view owns it and makes it again as it needs, and the frame showing the view reaches
// it through the view, lays it out, draws it and hands it the pointer over it. It is the host its elements answer to
// for their events and their repaints; the gestures over them are the frame's, which holds them.
class view_controls_host : public view_host
{
public:
	view_state& _state;
	view_scroller _scroller;
	// The frame the view is drawn in, which draws the panel and holds the gestures over it: the view's host, which
	// outlives the view, and so the panel.
	ui::element_host& _holder;
	// Where the panel is in that frame. Its elements are laid out in the frame's coordinates, and move
	// up by its scroll.
	recti _bounds;
	std::vector<view_element_ptr> _controls;
	// The controls a run disabled, by id: those still in the panel as it ends are enabled again.
	std::vector<ui::element_id> _disabled_for_run;
	core::color _clr = core::color(ui::style::colors.dialog_text);
	int _layout_height = 0;
	int _layout_width = 0;
	render::column_widths _label_width;
	// Set by a view whose panel exists to be typed into. Applied after the first layout, which is when
	// the panel's frame first finds its controls.
	std::function<void()> initial_focus;
	// What reaches the panel from a worker comes only while it lives.
	platform::ui_scope _scope;

	view_controls_host(view_state& s, ui::element_host& holder) : _state(s), _holder(holder)
	{
		// Drawn among the view's frame's other content, so a scroll draws the panel again.
		_scroller.moves_pixels = false;
	}

	~view_controls_host() override = default;

	// Puts c at the foot of the panel's column, which holds it from then on. A panel that keeps a reference to it makes
	// its controls once, as it is made, and never clears them, so the reference lasts as long as the panel.
	template <class T> T& add(std::unique_ptr<T> c)
	{
		auto& added = *c;
		_controls.emplace_back(std::move(c));
		return added;
	}

	pointi elements_offset() const { return -_scroller.scroll_offset(); }

	virtual void layout_controls(render::measure_context& mc)
	{
		if (_controls.empty()) return;

		const auto layout_padding = core::round(mc.padding1 / mc.scale_factor);
		auto avail_bounds = _bounds;
		avail_bounds.right -= mc.scroll_width + layout_padding;

		mc.col_widths = {};
		flex_container_layout column;
		column.direction = flex_direction::column;
		column.wrap = flex_wrap::no_wrap;
		column.align_items = flex_align::start;
		column.padding = {layout_padding, layout_padding};
		const auto height = layout_flex_elements(_controls, mc, avail_bounds, column).cy;

		_layout_height = height;
		_layout_width = avail_bounds.width();
		_label_width = mc.col_widths;

		const recti scroll_bounds{_bounds.right - mc.scroll_width, _bounds.top, _bounds.right, _bounds.bottom};
		const recti client_bounds{_bounds.left, _bounds.top, _bounds.right - mc.scroll_width, _bounds.bottom};
		_scroller.layout({_layout_width, _layout_height}, client_bounds, scroll_bounds);
	}

	// Laid out by the view's frame, in the part of it bounds says.
	void layout_panel(render::measure_context& mc, const recti bounds)
	{
		_bounds = bounds;
		layout_controls(mc);

		if (initial_focus && !_controls.empty() && !bounds.is_empty())
		{
			const auto claim = std::move(initial_focus);
			initial_focus = {};
			claim();
		}
	}

	void render_panel(render::draw_context& dc) const
	{
		if (_bounds.is_empty()) return;

		const auto colors = dc.colors;
		dc.colors.background = ui::style::colors.dialog_background;
		dc.colors.foreground = ui::style::colors.dialog_text;
		dc.colors.selected = ui::style::colors.dialog_selected_background;
		dc.col_widths = _label_width;

		{
			render::scoped_clip clip(dc, _bounds);
			dc.draw_rect(_bounds, core::color(dc.colors.background, 1.0f));

			const auto offset = elements_offset();

			for (const auto& c : _controls)
			{
				if (c->is_visible()) c->render(dc, offset);
			}

			_scroller.draw_scroll(dc);
		}

		dc.colors = colors;
	}

	void visit_elements(core::function_ref<void(view_element&, pointi)> visit) override
	{
		const auto offset = elements_offset();
		for (const auto& c : _controls)
			if (c) visit(*c, offset);
	}

	void populate()
	{
		const view_element_event e{view_element_event_type::populate, this};

		for (const auto& c : _controls)
		{
			c->dispatch_event(e);
		}
	}

	// Every control in the panel takes input, or none does: while the view's task runs.
	void enable(const bool enable)
	{
		auto changed = false;

		if (enable)
		{
			// Restore only the controls the run disabled; selection-dependent actions own their own state.
			for (const auto& c : _controls)
			{
				if (std::ranges::find(_disabled_for_run, c->id()) != _disabled_for_run.end()) c->enable(true);
			}
			changed = !_disabled_for_run.empty();
			_disabled_for_run.clear();
		}
		else
		{
			for (const auto& c : _controls)
			{
				if (!c->is_enabled()) continue;
				c->enable(false);
				_disabled_for_run.emplace_back(c->id());
				changed = true;
			}
		}

		if (changed) frame().invalidate(_bounds);
	}

	// Drawn by the view's frame, never laid out or painted as a frame of its own.
	void on_window_layout(render::measure_context& /*mc*/, const sizei /*extent*/, bool /*is_minimized*/) override {}

	void on_window_paint(render::draw_context& /*dc*/) override {}

	bool on_event(const ui::frame_event& event) override
	{
		return ui::dispatch_or(event, [this](const ui::frame_event& e) { return view_host::on_event(e); },
		                       [this](const ui::wheel_event& e) -> bool { return on_wheel(e); },
		                       [this](const ui::focus_changed_event& e) { focus_changed(e.has_focus, e.child); },
		                       [this](const ui::command_hover_event& e) { command_hover(e.command, e.window_bounds); });
	}

	ui::frame& frame() const override { return _holder.frame(); }

	// What a dialog its controls open is over: the frame it is drawn in.
	ui::frame& owner() override { return frame(); }

	void controller_changed() override { _state.invalidate_view(view_invalid::tooltip); }

	void invalidate_element(const view_element& /*e*/) override { frame().invalidate(_bounds); }

	// The gestures over the panel are the frame's, which holds them, so one acting on an element of the panel goes
	// as the element goes. The panel's own bar is the panel's, whose view resets the frame's gesture before it makes
	// the panel again.
	view_controller_ptr controller_from_location(const pointi loc, hit_test_context& ctx) override
	{
		if (_scroller.can_scroll() && ctx.occluded(_scroller.scroll_bounds()))
		{
			return std::make_unique<scroll_controller>(_holder, _scroller, _scroller.scroll_bounds());
		}

		const auto offset = elements_offset();

		for (const auto& e : _controls)
		{
			if (!e->is_visible()) continue;
			auto controller = e->controller_from_location(_holder, loc, offset, ctx);
			if (controller) return controller;
		}

		return nullptr;
	}

	// A wheel over something in the panel that scrolls - a list of results - turns that; elsewhere it
	// scrolls the panel.
	bool on_wheel(const platform::wheel_event& e)
	{
		if (e.axis != platform::wheel_axis::vertical) return false;
		const auto offset = elements_offset();

		for (const auto& c : _controls)
		{
			if (c->is_visible() && c->wheel(e.loc, offset, e.delta)) return true;
		}

		_scroller.offset(*this, 0, -(e.delta / 2));
		return _scroller.can_scroll();
	}

	virtual void options_changed()
	{
		for (const auto& c : _controls)
		{
			if (c)
			{
				ui::walk_tree(*c, {}, true, [](ui::element& e, pointi, bool, bool)
				{
					if (e.kind == ui::element_kind::control) static_cast<ui::control&>(e).options_changed();
				});
			}
		}
	}

	// A control taking the focus is scrolled into view.
	void focus_changed(bool has_focus, ui::control* const child)
	{
		if (has_focus && child) scroll_into_view(child->bounds);
	}

	// Scrolls the panel so what has the focus, at bounds in the panel's content, is in view.
	void scroll_into_view(const recti bounds)
	{
		const auto client = _scroller.client_bounds();
		auto y = _scroller.scroll_offset().y;

		if (bounds.top - y < client.top)
		{
			y = bounds.top - client.top;
		}
		else if (bounds.bottom - y > client.bottom)
		{
			y = bounds.bottom - client.bottom;
		}

		_scroller.scroll_offset(*this, 0, y);
	}

	void command_hover(const ui::command_ptr& c, const recti window_bounds) { _state.command_hover(c, window_bounds); }

	// bounds are this frame's; the menu opens where they are on the screen, as the view frame's do.
	void track_menu(const recti bounds, const std::vector<ui::command_ptr>& commands) override
	{
		auto& f = frame();
		_state.track_menu(f, bounds.offset(f.client_to_screen({})), commands);
	}

	void invalidate_view(const view_invalid invalid) override { _state.invalidate_view(invalid); }
};

// The part of a view's panel with this id, found for this use alone: null without a panel, or where the panel holds no
// such part - as when the view has made it again since. A view keeps the ids of the parts it changes after making them.
template <class T> T* find_panel_part(const std::unique_ptr<view_controls_host>& panel, const ui::element_id id)
{
	return panel && id ? panel->find<T>(id) : nullptr;
}

inline review_list::review_list(view_state& state, ui::element_host& host) : _state(state), _host(host)
{
}

inline review_list::~review_list()
{
	_rows.clear();
}

// A row under the pointer: lit while the pointer is over it, and picked out by a press - alone, toggled with Ctrl,
// or as the range from the anchor with Shift - as an entry is wherever a list is selected from.
class review_row_controller final : public view_controller
{
	review_list& _list;
	review_list::row_element_ptr _row;

public:
	review_row_controller(ui::element_host& host, review_list& list, review_list::row_element_ptr row,
	                      const recti bounds) : view_controller(host, bounds), _list(list), _row(std::move(row))
	{
		_list.hover_row(_row);
	}

private:
	void released() noexcept override
	{
		if (_list._hover_row == _row) _list.hover_row(nullptr);
	}

public:
	bool on_event(const ui::controller_event& event) override
	{
		return ui::dispatch(event,
		                    [this](const ui::pointer_down_event& e)
		{
			if (e.button != platform::pointer_button::left) return;
			_list.click_row(_row, e.keys.primary(), e.keys.shift);
		}, [this](const ui::pointer_leave_event&)
		{
			if (_list._hover_row == _row) _list.hover_row(nullptr);
		});
	}
};

inline view_controller_ptr review_list::controller_from_location(ui::element_host& host, const pointi loc,
                                                                 hit_test_context& ctx)
{
	if (_progress.active) return nullptr;

	// A divider sits over the edges of the headings either side of it, so it is found first.
	for (int i = 0; i < column_count() - 1 && !_rows.empty(); ++i)
	{
		if (ctx.occluded(_col_divider_bounds[i]))
		{
			const auto changed = [this]
			{
				_state.invalidate_view(view_invalid::view_layout);
			};
			const auto active = [this, i](const bool held)
			{
				_divider_active = held ? i : -1;
			};
			auto actions = ui::column_divider_actions(_table_columns, i, changed, active);
			return std::make_unique<ui::table_divider_controller>(host, _col_divider_bounds[i], std::move(actions));
		}
	}

	for (int i = 0; i < static_cast<int>(_heading_cells.size()) && !_rows.empty(); ++i)
	{
		if (_headings[i].sortable && ctx.occluded(_heading_cells[i].bounds))
		{
			const auto pressed = [this, i](const bool down)
			{
				_pressed_heading = down ? i : -1;
			};
			const auto click = [this, i]
			{
				click_heading(i);
			};
			return std::make_unique<ui::table_heading_controller>(host, _heading_cells[i].bounds, pressed, click);
		}
	}

	if (ctx.occluded(_scroller.scroll_bounds()))
	{
		return std::make_unique<scroll_controller>(host, _scroller, _scroller.scroll_bounds());
	}

	if (const auto row = row_at(loc))
	{
		const auto bounds = row->bounds.offset(-_scroller.scroll_offset());
		if (ctx.occluded(bounds)) return std::make_unique<review_row_controller>(host, *this, row, bounds);
	}

	return nullptr;
}
