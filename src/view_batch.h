// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Shared preview and processing view for batch conversion, metadata, and date tools.

#pragma once

#include "view_list.h"
#include "app_util.h"

enum class batch_tool_mode
{
	convert,
	metadata,
	adjust_date,
};

// The longest side Convert writes a row at, or 0 to keep its size. An image already within the limit
// keeps its own size, as the review shows it, rather than being enlarged to the limit; one whose size is
// not known yet takes the limit, so a large one is still reduced.
int convert_max_side(sizei dimensions, int max_side);

class batch_tool_view final : public review_list
{
	batch_tool_mode _mode = batch_tool_mode::convert;
	std::string _title;
	std::vector<convert_item_plan> _convert_plan;
	// The plan probes the filesystem on a worker, so the rows can be describing an older one.
	bool _plan_valid = false;
	// A plan is on its way: it is set while the worker plans, as _plan_valid is cleared when the view closes too.
	bool _reviewing = false;
	uint64_t _plan_generation = 0;
	// What a result summary calls each reviewed row, in row order.
	std::vector<std::string> _row_names;
	core::date_t _original_start;
	core::date_t _new_start;
	bool _new_start_seeded = false;
	std::string _metadata_title;
	std::string _metadata_comment;
	std::string _metadata_synopsis;
	int _metadata_rating = 0;
	int _metadata_year = 0;
	core::date_t _metadata_date_original;
	core::date_t _metadata_date_created;
	core::xy8 _metadata_episode = {0, 0};
	int _metadata_season = 0;
	core::xy8 _metadata_track = {0, 0};
	core::xy8 _metadata_disk = {0, 0};
	// docs/design.md#metadata-editing-and-files: what each field was last filled with from the selection, and the
	// selection it was filled from. A field typed into since keeps what was typed as the selection changes.
	struct metadata_seed
	{
		std::string title, comment, synopsis, artist, caption, album, album_artist, genre, show;
		std::string copyright_notice, copyright_creator, copyright_source, copyright_credit, copyright_url;
		int rating = 0, year = 0, season = 0;
		core::xy8 episode = {0, 0}, track = {0, 0}, disk = {0, 0};
		core::date_t date_original, date_created;
	};
	metadata_seed _metadata_seed;
	std::vector<core::file_path> _metadata_seeded_for;
	bool _metadata_seeded = false;
	// The fields the selected items disagree on, by the value each control edits: they open empty and say so.
	std::vector<const void*> _metadata_mixed;
	// Edit description asked for the keyboard in Description as the panel opens.
	bool _focus_description = false;
	// Fills each field with what every selected item holds, when the editor opens and when the selection changes.
	void seed_metadata_fields();
	metadata_edits metadata_changes() const;
	void update_date_start();
	void refresh_convert();
	// Rebuilds the convert rows from the plan already in hand. Touches no filesystem.
	void describe_convert_plan();
	void refresh_metadata();
	void refresh_dates();
	// Names on the status line whatever is stopping Run, so the view and the toolbar agree.
	void append_blocked_reason();
	void run_convert();
	void run_metadata();
	void run_dates();
	// A row Edit metadata or Adjust Date writes: the item, and for a date shift the date it moves to.
	struct update_request
	{
		core::file_path path;
		core::cached xmp;
		std::optional<core::date_t> date_original;
	};
	// Writes the edits every row shares - with each row's own date, where it has one - a row at a time on a worker,
	// and hands the run back as one change.
	void run_updates(icon_index icon, std::string title, std::vector<update_request> requests, metadata_edits edits);
	// Shows what the finished run did to each reviewed row, its statuses in plan order, and concludes the status
	// line with the counts and the first error.
	void show_run_results(const std::vector<item_status>& statuses, std::string_view error);
	// What a run's worker reports back on the UI thread: one status per row, the fault that stopped it before any row
	// was tried, the first error, and what it changed. Made as the run starts, it reaches the view only while the view
	// lives, and holds the run's detached file handles until then.
	using run_results = std::function<void(std::vector<item_status>, std::string, std::string, session_change)>;
	run_results finish_run(size_t generation, std::shared_ptr<detach_file_handles> detach, std::string title);
	// The progress a run's worker reports back on the UI thread: the row it has reached, and how many it has tried.
	std::function<void(size_t, size_t)> reach_run_row(size_t generation);
	// Called from the worker: hands a finished run back to the UI thread.
	static void queue_run_results(const view_state& s, const run_results& finished, std::vector<item_status> statuses,
	                              std::string fatal, std::string first_error, session_change change);

public:
	batch_tool_view(view_state& state, ui::element_host& host) : review_list(state, host) { col_count = 3; }

	void mode(const batch_tool_mode value)
	{
		_mode = value;
		// Adjust Date adds the tag each row shifts, which can differ from row to row.
		col_count = value == batch_tool_mode::adjust_date ? 4 : 3;
	}
	batch_tool_mode mode() const { return _mode; }
	// Edit description: Edit metadata, opening with the keyboard in Description.
	void focus_description_on_opening() { _focus_description = true; }
	// The start Adjust Date moves the selection to, as its date control sets it.
	void new_start_for_tests(const core::date_t value)
	{
		_new_start = value;
		_new_start_seeded = true;
	}
	// What Edit metadata's Title, Comment and Year fields hold, and whether Title says the selection differs.
	struct metadata_fields_shown
	{
		std::string title;
		std::string comment;
		int year = 0;
		bool title_mixed = false;
	};
	metadata_fields_shown metadata_fields_for_tests() const
	{
		return {_metadata_title, _metadata_comment, _metadata_year,
		        std::ranges::find(_metadata_mixed, static_cast<const void*>(&_metadata_title)) !=
		            _metadata_mixed.end()};
	}
	// Types into Edit metadata's Title field, as a user does, which ticks it while it holds something other than what
	// it opened with.
	void type_title_for_tests(const std::string_view text)
	{
		_metadata_title = text;
		setting.set_title = _metadata_title != _metadata_seed.title;
		refresh();
	}
	void run();
	text_t run_text() const;
	void refresh() override;
	// Encoding settings cannot move a destination, so they re-describe the reviewed rows instead of
	// paying for a fresh existence probe of every one of them.
	void refresh_encode_settings();
	void activate(sizei extent) override;
	void deactivate() override;
	bool can_run() const;
	// Why Run is refused, or empty when it is available. The status line and the dimmed button both
	// answer from here, so they cannot disagree about what would make the tool work.
	std::string run_blocked_reason() const;
	// Refresh means one thing in every mode: re-plan from what is on disk now. That is worth doing
	// during review, and it is the only way out of results mode, so it is offered whenever idle.
	bool can_refresh() const { return !progress().active && showing_results(); }
	view_controls_host& controls(ui::frame& owner);
	std::string_view title() override;
	view_bars bars() const override;
	text_t empty_message() override { return tt.no_items_selected_message; }
	std::array<text_t, max_col_count> col_titles() override;
	// Adjust Date's dates sort latest first, as dates do wherever a heading sorts them.
	bool column_first_ascending(const int col) const override
	{
		return !(_mode == batch_tool_mode::adjust_date && (col == 1 || col == 2));
	}
	std::string_view operation_name() const override;
	bool reviewing() const override { return _reviewing; }

	void exit() override
	{
		if (!confirm_exit_while_processing(operation_name())) return;
		_state.view_mode(view_type::items);
	}
};
