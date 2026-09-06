// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Tags reviewing a tag renamed or removed across the collection, and the undo of the last bulk change: finding
// the items that hold the tag, what the change does to each, the run and its Undo, the panel, and completing a new
// name from the collection's tags. docs/design.md#a-tag-everywhere and docs/design.md#undoing-a-bulk-change.

#include "pch.h"
#include "model.h"
#include "model_bulk_change.h"
#include "model_index.h"
#include "app_commands.h"
#include "app_util.h"
#include "view_tag_review.h"

ui::word_completions complete_tag_name(const std::string_view text, const size_t caret, const tag_vocabulary& known)
{
	ui::word_completions result;

	// The field is one tag, so it is completed from its first letter, and only with the caret at its end: a
	// completion in the middle would leave the rest of what is typed after itself.
	if (caret != text.size()) return result;
	const auto start = text.find_first_not_of(' ');
	if (start == std::string_view::npos) return result;

	result.start = start;
	result.offers = tags_completing(text.substr(start), known);
	return result;
}

std::optional<tag_review_edit> plan_tag_review(const std::string_view item_tags, const std::string_view tag,
                                               const std::string_view new_name)
{
	const tag_set held(item_tags);
	const auto name = core::trim(new_name);
	std::vector<std::string> spellings;
	auto holds_name = false;

	for (auto i = 0; i < static_cast<int>(held.size()); ++i)
	{
		if (same_tag(held[i], tag)) spellings.emplace_back(held[i]);
		else if (!name.empty() && same_tag(held[i], name)) holds_name = true;
	}

	if (spellings.empty()) return std::nullopt;

	tag_review_edit result;
	result.written.remove_tags = tag_set(spellings);
	result.undo.add_tags = tag_set(spellings);

	if (!name.empty() && !holds_name)
	{
		result.written.add_tags.add_one(name);
		result.undo.remove_tags.add_one(name);
	}

	// As the write applies an edit: what it takes off, then what it adds.
	auto after = held;
	after.remove(result.written.remove_tags);
	after.add(result.written.add_tags);
	after.make_unique();
	result.after = after.to_string();
	if (result.after == held.to_string()) return std::nullopt;
	return result;
}

// Why an item's metadata cannot be written, as the batch write would refuse it; empty where it can be.
static std::string cannot_change(const df::item_element_ptr& item)
{
	const auto checked = df::item_set(df::item_elements{item})
	                         .can_process(df::process_items_type::can_save_metadata, false, {});
	if (checked.success()) return {};

	switch (checked.code)
	{
	case df::process_result_code::read_only: return std::string(tt.not_supported_readonly.sv());
	case df::process_result_code::cannot_embed_xmp: return std::string(tt.not_supported_readonly_metadata.sv());
	case df::process_result_code::cannot_edit: return str_format(tt.cannot_edit_fmt.sv(), checked.first_file_extension);
	default: return checked.to_string();
	}
}

void tag_review_view::review_tag(std::string tag, const bool rename)
{
	if (progress().active) return;

	_subject = subject::change;
	_tag = std::move(tag);
	_rename = rename;
	_new_name.clear();
	_holders.reset();
	_plan.clear();
	_made = 0;
	const auto generation = ++_generation;

	// Found where a search for the tag looks, across the collection, then kept to the items holding exactly it, as a
	// search for a tag with a wildcard in it would find more. A newer review cancels the search of the one before.
	static std::atomic_int version;
	++version;

	auto publish = _scope.guard([this, generation](index_state::query_item_results found)
	{
		if (_generation != generation || _subject != subject::change) return;

		_holders = std::make_shared<const df::item_elements>(
			_state.item_index.materialize_query_items(std::move(found), _state.existing_items()).items());
		show_target();
		refresh();
		// The panel says how many were found, which it is laid out again for.
		_state.invalidate_view(view_invalid::app_layout);
	});

	_state.queue_async(async_queue::query,
	                   [&index = _state.item_index, &async = _state._async, publish = std::move(publish),
	                    search = df::search_t().with(prop::tag, _tag), tag = _tag, token = core::cancel_token(version)]
	{
		index_state::query_item_results found;
		index.query_items(search, [&found](index_state::query_item_results results, bool)
		{ found = std::move(results); }, token);

		std::erase_if(found, [&tag](const index_state::query_item& result)
		{
			if (result.kind != index_state::query_item_kind::file) return true;
			const auto md = result.file.metadata.load();
			if (!md) return true;
			const tag_set held(md->tags.sv());
			for (auto i = 0; i < static_cast<int>(held.size()); ++i)
				if (same_tag(held[i], tag)) return false;
			return true;
		});

		async.queue_ui([publish, found = std::move(found)]() mutable { publish(std::move(found)); });
	});

	refresh();
}

void tag_review_view::review_undo()
{
	if (progress().active) return;

	_subject = subject::undo;
	_tag.clear();
	_rename = false;
	_new_name.clear();
	_holders.reset();
	_plan.clear();
	_made = 0;
	++_generation;
	refresh();
}

void tag_review_view::deactivate()
{
	abandon_processing();
	_rows.clear();
	_status.clear();
	_subject = subject::none;
	_holders.reset();
	_plan.clear();
	_made = 0;
	++_generation;
	_info = 0;
	_count = 0;
}

std::vector<review_list::row_element_ptr> tag_review_view::change_rows()
{
	std::vector<row_element_ptr> rows;
	if (!_holders) return rows;

	const auto changed_color = ui::style::tone_text(ui::style::tone::accent);
	const auto unchanged_color = ui::style::tone_text(ui::style::tone::muted);
	const auto name = _rename ? std::string(core::trim(_new_name)) : std::string{};
	// Renaming waits for the name.
	const auto named = !_rename || !name.empty();
	// After the rows the run reports, so what it reports lands on the rows it describes.
	std::vector<row_element_ptr> unchanged;

	for (const auto& item : *_holders)
	{
		auto row = std::make_shared<row_element>(*this);
		row->_text[0] = std::string(item->name());

		const auto reason = cannot_change(item);
		const auto md = item->metadata();
		auto edit = named && reason.empty() && md ? plan_tag_review(md->tags.sv(), _tag, name) : std::nullopt;

		if (edit)
		{
			row->_text[2] = edit->after;
			row->_text_color[2] = changed_color;
			row->_icons[1] = icon_index::next;
			row->_work_index = static_cast<int>(_plan.size());
			_plan.emplace_back(item, std::move(*edit));
			rows.emplace_back(std::move(row));
		}
		else
		{
			row->_text[2] = reason.empty() ? std::string(tt.tags_unchanged.sv()) : reason;
			row->_text_color[2] = unchanged_color;
			unchanged.emplace_back(std::move(row));
		}
	}

	rows.insert(rows.end(), unchanged.begin(), unchanged.end());
	return rows;
}

std::vector<review_list::row_element_ptr> tag_review_view::undo_rows()
{
	std::vector<row_element_ptr> rows;
	const auto change = _state.last_bulk_change();
	if (!change) return rows;

	const auto changed_color = ui::style::tone_text(ui::style::tone::accent);
	const auto items = _state.bulk_change_items(*change);

	for (size_t n = 0; n < items.size() && n < change->items.size(); ++n)
	{
		// What Undo leaves the item, from what the item shows now.
		const auto& undo = *change->items[n].undo;
		const auto md = items[n]->metadata();
		tag_set after(md ? md->tags.sv() : std::string_view{});
		after.remove(undo.remove_tags);
		after.add(undo.add_tags);
		after.make_unique();

		auto row = std::make_shared<row_element>(*this);
		row->_text[0] = std::string(items[n]->name());
		row->_text[2] = after.to_string();
		row->_text_color[2] = changed_color;
		row->_icons[1] = icon_index::next;
		row->_work_index = static_cast<int>(n);
		rows.emplace_back(std::move(row));
	}

	return rows;
}

void tag_review_view::refresh()
{
	// The worker reports against the reviewed rows, so rebuilding them under it would point its results at others.
	if (progress().active) return;
	_showing_results = false;
	_plan.clear();

	auto rows = _subject == subject::undo ? undo_rows() : change_rows();
	const auto changes = _subject == subject::undo ? rows.size() : _plan.size();
	review_rows(std::move(rows));

	_status = reviewing() ? std::string(tt.searching_text.sv()) : std::format("{} {}", changes, tt.changes);
	show_target();
	_state.invalidate_view(view_invalid::view_layout | view_invalid::controller | view_invalid::status |
	                       view_invalid::command_state);
}

bool tag_review_view::can_run() const
{
	// A finished run's rows say what it did, not what a run would do.
	return _subject == subject::change && !showing_results() && !_plan.empty();
}

void tag_review_view::run()
{
	if (!can_run() || progress().active) return;

	const auto name = _rename ? std::string(core::trim(_new_name)) : std::string{};
	metadata_edits named;
	named.remove_tags.add_one(_tag);
	if (!name.empty()) named.add_tags.add_one(name);

	bulk_change change;
	change.icon = icon_index::tag;
	change.what = describe_edits(named, tt.tag_add_remove.sv());
	change.view = view_type::tags;

	// Most items take the same edits, which they share rather than each holding a copy.
	std::vector<bulk_change_item> distinct;
	df::item_elements items;
	items.reserve(_plan.size());
	change.items.reserve(_plan.size());

	for (const auto& [item, edit] : _plan)
	{
		const auto found = std::ranges::find_if(distinct, [&edit](const bulk_change_item& d)
		{
			return d.written->remove_tags == edit.written.remove_tags && d.written->add_tags == edit.written.add_tags &&
			       d.undo->remove_tags == edit.undo.remove_tags && d.undo->add_tags == edit.undo.add_tags;
		});

		if (found == distinct.end())
		{
			distinct.push_back({{},
			                    std::make_shared<const metadata_edits>(edit.written),
			                    std::make_shared<const metadata_edits>(edit.undo)});
			change.items.push_back({item->path(), distinct.back().written, distinct.back().undo});
		}
		else
		{
			change.items.push_back({item->path(), found->written, found->undo});
		}

		items.emplace_back(item);
	}

	begin_processing(items.size());
	const auto processing_generation = this->processing_generation();
	const auto cancel_source = processing_cancel_source();
	const auto review_status = _status;
	_status = std::string(tt.processing.sv());

	const auto results = make_run_status(*this, processing_generation, cancel_source, review_status);
	_made = _state.run_bulk_change(results, std::move(change), items, &_host);
	if (!name.empty()) _state.recent_tags.add(name);
}

bool tag_review_view::can_undo() const
{
	const auto& change = _state.last_bulk_change();
	if (!change || change->view != view_type::tags || progress().active) return false;
	if (_subject == subject::undo) return !showing_results();
	// The result of the change this review made, while it is still the last.
	return _subject == subject::change && showing_results() && change->id == _made;
}

void tag_review_view::undo()
{
	if (!can_undo()) return;

	// The rows become the change's own, in the order Undo reaches them, for its results to land on.
	_subject = subject::undo;
	refresh();

	const auto& change = _state.last_bulk_change();
	begin_processing(change->items.size());
	const auto processing_generation = this->processing_generation();
	const auto cancel_source = processing_cancel_source();
	const auto review_status = _status;
	_status = std::string(tt.processing.sv());

	const auto results = make_run_status(*this, processing_generation, cancel_source, review_status);
	_state.undo_bulk_change(results, &_host);
}

view_bars tag_review_view::bars() const
{
	// Each state offers what it can do: run the change, Undo it - in its result, or reviewed again - or nothing more.
	if (can_undo()) return task_view_bars({commands::tags_undo});
	if (_subject == subject::change && !showing_results()) return task_view_bars({commands::tags_run});
	return task_view_bars({});
}

void tag_review_view::show_target()
{
	if (auto* const info = find_panel_part<view_info_element>(_panel, _info))
	{
		if (_subject == subject::undo)
		{
			const auto& change = _state.last_bulk_change();
			info->heading(tt.platform_text.menu_undo.sv());
			info->text(change ? std::string_view(change->what) : std::string_view{});
		}
		else
		{
			info->heading(tt.tags_title.sv());
			info->text(str_format(_rename ? tt.tag_rename_info_fmt.sv() : tt.tag_remove_info_fmt.sv(), _tag));
		}
	}

	if (auto* const count_text = find_panel_part<text_element>(_panel, _count))
	{
		std::optional<size_t> count;
		if (_subject == subject::undo)
		{
			if (const auto& change = _state.last_bulk_change()) count = change->items.size();
		}
		else if (_holders)
		{
			count = _holders->size();
		}

		count_text->text(count ? format_plural_text(tt.title_item_count_fmt, static_cast<int64_t>(*count))
		                       : std::string(tt.searching_text.sv()));
	}
}

view_controls_host& tag_review_view::controls(ui::frame& owner)
{
	_panel = std::make_unique<view_controls_host>(_state, _host);
	auto* const result = _panel.get();
	std::vector<view_element_ptr> controls;

	auto info = std::make_unique<view_info_element>(_subject == subject::undo ? icon_index::undo : icon_index::tag,
	                                                std::string_view{}, std::string_view{});
	_info = info->id();
	controls.emplace_back(std::move(info));
	auto count = std::make_unique<text_element>(tt.searching_text);
	_count = count->id();
	controls.emplace_back(std::move(count));

	ui::edit_control* name_raw = nullptr;

	if (_subject == subject::change && _rename)
	{
		controls.emplace_back(std::make_unique<divider_element>());
		auto complete =
			[names = collection_tag_vocabulary(_state, _tag)](const std::string_view text, const size_t caret)
		{
			return complete_tag_name(text, caret, *names);
		};
		auto name = std::make_unique<ui::edit_control>(owner, tt.tag_new_name, _new_name, [this](const std::string_view)
		{ refresh(); }, std::move(complete));
		name_raw = name.get();
		controls.emplace_back(std::move(name));
	}

	controls.emplace_back(std::make_unique<divider_element>());
	controls.emplace_back(std::make_unique<text_element>(tt.bulk_undo_info));

	for (const auto& c : controls)
	{
		c->margin.cx = 8;
		c->margin.cy = 4;
	}

	result->_controls = std::move(controls);
	// A rename waits for its name, so the panel opens ready for typing it.
	if (name_raw)
	{
		result->initial_focus = [name_raw]
		{
			name_raw->focus();
		};
	}

	show_target();
	return *result;
}
