// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Tagging workflow view. Adds and removes tags across the visibly selected set
// using the same selector, preview, run and results steps as the other task views, completing each tag typed from
// the tags the collection holds.

#pragma once

#include "view_list.h"

using view_controls_host_ptr = std::shared_ptr<view_controls_host>;

// One entry of the tag action field: the tag and whether it is being added (true) or removed.
using tag_action = std::pair<std::string, bool>;

// The action field is a list of terms, each optionally prefixed with '-' to remove. Parsing
// keeps the last modifier seen for a tag and matches tags case-insensitively; serializing is
// the exact inverse, quoting any tag that contains white space (issue #228).
std::vector<tag_action> parse_tag_actions(std::string_view text);
std::string serialize_tag_actions(const std::vector<tag_action>& actions);

// The tags known to the collection, and how many items hold each, as completion ranks them.
using tag_vocabulary = std::vector<std::pair<std::string, uint64_t>>;

// The tags completion offers: the collection's, by how many items hold each, then the favourite and recent ones,
// leaving out `leave_out` - a tag being renamed, which offering would change nothing.
std::shared_ptr<const tag_vocabulary> collection_tag_vocabulary(const view_state& state,
                                                                std::string_view leave_out = {});

// The known tags a typed word completes: those it begins, then those with a later word it begins, each the most held
// first, twenty at most. A tag spelt exactly as typed is left out, as choosing it would change nothing.
std::vector<std::string> tags_completing(std::string_view typed, const tag_vocabulary& known);

// Issue #157: what completes the tag being typed at the caret of a field of tags - after a leading '-' or '#', inside
// quotes or not, at the end of what is typed - from the tags known, written as the field needs them, quoted where
// they hold a space.
ui::word_completions complete_tag_at(std::string_view text, size_t caret, const tag_vocabulary& known);

class tags_view final : public review_list, public std::enable_shared_from_this<tags_view>
{
	// The action field: what to add or remove, not a view of current state (issue #228).
	std::string _tags;

	std::vector<std::string> _adds;
	std::vector<std::string> _removes;

	// Backing storage for the string_views handed to the recommended-word toolbars.
	std::vector<std::string_view> _favorite_words;
	std::vector<std::string_view> _common_words;
	std::vector<std::string_view> _existing_words;
	core::string_counts _common_counts;
	core::string_counts _existing_counts;

	std::shared_ptr<ui::multi_line_edit_control> _edit;
	ui::recommended_words_control::refresh_group _word_refresh;

	std::string _title;

public:
	tags_view(view_state& state, view_host_ptr host) : review_list(state, std::move(host)) { col_count = 3; }

	std::array<text_t, max_col_count> col_titles() override
	{
		return std::array<text_t, max_col_count>{tt.tags_column_item, text_t{}, tt.tags_column_result, text_t{}};
	}

	text_t empty_message() override { return tt.tags_view_empty_message; }

	std::string_view operation_name() const override { return tt.tag_add_remove; }

	void exit() override
	{
		if (!confirm_exit_while_processing(operation_name())) return;
		_state.view_mode(view_type::items);
	}

	void run();
	void refresh() override;
	bool can_run() const;

	// Issue #157: what the tags field completes the tag being typed from - the collection's tags as they are when the
	// panel is made.
	std::function<ui::word_completions(std::string_view, size_t)> tag_completion() const;

	void activate(const sizei extent) override
	{
		review_list::activate(extent);
		refresh();
	}

	void deactivate() override
	{
		abandon_processing();
		_rows.clear();
		_adds.clear();
		_removes.clear();
		_status.clear();
	}

	std::string_view title() override
	{
		_title = std::format("{}: {}", core::app_name(), tt.tag_add_remove);
		return _title;
	}

	view_bars bars() const override;

	view_controls_host_ptr controls(const ui::frame_ptr& owner);

private:
	void parse_tags();
	void toggle_action(std::string_view tag, bool positive);
	bool contains_action(std::string_view tag, bool positive) const;
	void refresh_words() const;
};
