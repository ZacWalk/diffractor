// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Tags reviewing a tag renamed or removed across the collection, and the undo of the last bulk change, shown in
// place of the selection's review: docs/design.md#a-tag-everywhere and docs/design.md#undoing-a-bulk-change. It lists
// every item holding the tag with what the change leaves it, writes through view_state's bulk change so the result
// offers Undo, and completes a new name from the tags the collection holds.

#pragma once

#include "view_list.h"
#include "view_tags.h"

// Issue #157, for a field holding one tag: the known tags that complete what is typed, as tags_completing ranks them,
// from its first letter after any leading spaces and only with the caret at its end.
ui::word_completions complete_tag_name(std::string_view text, size_t caret, const tag_vocabulary& known);

// What renaming a tag, or taking it off, does to one item: the edit written, the edit that puts the item back, and its
// tags after. Nothing for an item that does not hold the tag, or that the change would leave as it is. The item's own
// spellings of the tag are what is taken off and put back; a new name the item holds already joins it, keeping its
// spelling, so putting the item back takes nothing of it away; an empty new name takes the tag off.
struct tag_review_edit
{
	metadata_edits written;
	metadata_edits undo;
	std::string after;
};

std::optional<tag_review_edit> plan_tag_review(std::string_view item_tags, std::string_view tag,
                                               std::string_view new_name);

class tag_review_view final : public review_list, public std::enable_shared_from_this<tag_review_view>
{
	enum class subject
	{
		none,
		// A tag renamed or taken off.
		change,
		// What Undo puts back of the last bulk change.
		undo,
	};

	subject _subject = subject::none;
	// The tag, as the sidebar names it, whether it is renamed, and the name typed for it.
	std::string _tag;
	bool _rename = false;
	std::string _new_name;
	// The collection's items holding the tag, fixed as the review opened; null until they are found.
	std::shared_ptr<const df::item_elements> _holders;
	uint64_t _generation = 0;
	// What the change does to each item it changes, in the order the run writes them.
	std::vector<std::pair<df::item_element_ptr, tag_review_edit>> _plan;
	// The bulk change this review made, while it is the one Undo puts back.
	uint64_t _made = 0;

	// The parts of the panel that follow the review.
	std::shared_ptr<view_info_element> _info;
	std::shared_ptr<text_element> _count;
	std::string _title;

public:
	tag_review_view(view_state& state, view_host_ptr host) : review_list(state, std::move(host)) { col_count = 3; }

	std::array<text_t, max_col_count> col_titles() override
	{
		return std::array<text_t, max_col_count>{tt.tags_column_item, text_t{}, tt.tags_column_result, text_t{}};
	}

	text_t empty_message() override { return reviewing() ? tt.searching_text : text_t{}; }

	std::string_view operation_name() const override { return tt.tag_add_remove; }

	void exit() override
	{
		if (!confirm_exit_while_processing(operation_name())) return;
		_state.view_mode(view_type::items);
	}

	// Whether the view has something to review: until it is left, Tags shows it in place of the selection's review.
	bool is_open() const { return _subject != subject::none; }

	// Opens on a tag renamed, or taken off, across the collection: the items holding it are found off the UI thread,
	// then listed with what the change leaves them.
	void review_tag(std::string tag, bool rename);
	// Opens on the last bulk change, listing what Undo puts back.
	void review_undo();
	// Whether the rows show what Undo will put back, waiting for it to be pressed.
	bool reviews_undo() const { return _subject == subject::undo && !showing_results(); }

	bool can_run() const;
	void run();
	bool can_undo() const;
	void undo();

	void refresh() override;

	// The items holding the tag are still being found.
	bool reviewing() const override { return _subject == subject::change && !_holders; }

	void activate(const sizei extent) override
	{
		review_list::activate(extent);
		refresh();
	}

	void deactivate() override;

	std::string_view title() override
	{
		_title = std::format("{}: {}", core::app_name(), tt.tags_title);
		return _title;
	}

	view_bars bars() const override;

	view_controls_host_ptr controls(const ui::frame_ptr& owner);

private:
	std::vector<row_element_ptr> change_rows();
	std::vector<row_element_ptr> undo_rows();
	// What the panel says of the review as it changes: what it does, and to how many items.
	void show_target();
};
