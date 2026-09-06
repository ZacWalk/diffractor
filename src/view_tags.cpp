// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Tagging workflow view. Previews the resulting tags for every selected item and
// applies the add/remove actions using the shared run and progress model, completing each tag typed from the tags the
// collection holds, which the tag review's new name is completed from too.

#include "pch.h"
#include "model.h"
#include "model_db.h"
#include "model_index.h"
#include "model_tokenizer.h"
#include "util_top.h"
#include "files.h"
#include "app_command_status.h"
#include "view_tags.h"

#include "ui_controls.h"

std::vector<tag_action> parse_tag_actions(const std::string_view text)
{
	std::vector<tag_action> result;
	auto pos = 0_z;

	const auto skip_separator = [&]
	{
		while (pos < text.size() && core::is_separator(text[pos])) ++pos;
	};

	const auto read_quoted = [&](const char quote_char)
	{
		std::string tag;
		++pos;

		while (pos < text.size())
		{
			const auto c = text[pos++];

			if (c == quote_char)
			{
				if (pos < text.size() && text[pos] == quote_char)
				{
					tag += c;
					++pos;
				}
				else
				{
					break;
				}
			}
			else
			{
				tag += c;
			}
		}

		return tag;
	};

	const auto read_bare = [&]
	{
		const auto start = pos;
		while (pos < text.size() && !core::is_separator(text[pos])) ++pos;
		return std::string(text.substr(start, pos - start));
	};

	while (pos < text.size())
	{
		skip_separator();
		if (pos >= text.size()) break;

		auto positive = true;
		if (text[pos] == '-' || text[pos] == '!')
		{
			positive = false;
			++pos;
			skip_separator();
		}

		if (pos < text.size() && text[pos] == '#') ++pos;
		const auto quoted = pos < text.size() && (text[pos] == '"' || text[pos] == '\'');
		auto tag = quoted ? read_quoted(text[pos]) : read_bare();
		if (tag.empty()) continue;

		const auto found = std::ranges::find_if(result, [&tag](const tag_action& action)
		{ return core::icmp(action.first, tag) == 0; });

		if (found == result.end()) result.emplace_back(std::move(tag), positive);
		else found->second = positive;
	}

	return result;
}

static bool tag_action_needs_quote(const std::string_view tag)
{
	if (tag.empty()) return true;
	if (tag.front() == '-' || tag.front() == '!') return true;
	if (core::icmp(tag, "and") == 0 || core::icmp(tag, "or") == 0 || core::icmp(tag, tt.query_and) == 0 ||
	    core::icmp(tag, tt.query_or) == 0)
	{
		return true;
	}

	return std::ranges::any_of(tag, [](const char c)
	{ return core::is_separator(c) || c == '\'' || c == '"' || search_tokenizer::is_delimiter_char(c); });
}

static std::string quote_tag_action_literal(const std::string_view tag)
{
	if (!tag_action_needs_quote(tag)) return std::string(tag);

	const auto quote_char = !tag.contains('"') ? '"' : '\'';
	std::string result;
	result += quote_char;

	for (const auto c : tag)
	{
		result += c;
		if (c == quote_char) result += c;
	}

	result += quote_char;
	return result;
}

std::string serialize_tag_actions(const std::vector<tag_action>& actions)
{
	std::vector<std::string> parts;

	for (const auto& [tag, positive] : actions)
	{
		auto text = quote_tag_action_literal(tag);
		parts.emplace_back(positive ? std::move(text) : std::format("-{}", text));
	}

	return core::combine(parts, " ", false);
}

std::shared_ptr<const tag_vocabulary> collection_tag_vocabulary(const view_state& state,
                                                                const std::string_view leave_out)
{
	auto result = std::make_shared<tag_vocabulary>();
	core::hash_map<std::string, size_t, core::ihash, core::ieq> at;

	const auto add = [&](const std::string_view tag, const uint64_t count)
	{
		const auto name = core::trim(tag);
		if (name.empty() || (!leave_out.empty() && same_tag(name, leave_out))) return;
		const auto [found, added] = at.try_emplace(std::string(name), result->size());
		if (added) result->emplace_back(std::string(name), count);
		else (*result)[found->second].second += count;
	};

	for (const auto& [tag, counts] : state.item_index.distinct_tags()) add(tag, counts.total_items().count);
	for (const auto& tag : core::split(setting.favorite_tags, true)) add(tag, 0);
	for (const auto& tag : state.recent_tags.items()) add(tag, 0);

	return result;
}

std::vector<std::string> tags_completing(const std::string_view typed, const tag_vocabulary& known)
{
	std::vector<std::string> result;
	if (typed.empty()) return result;

	std::vector<const std::pair<std::string, uint64_t>*> leading;
	std::vector<const std::pair<std::string, uint64_t>*> later;

	for (const auto& entry : known)
	{
		const std::string_view tag = entry.first;
		if (tag == typed) continue;

		if (core::starts(tag, typed))
		{
			leading.emplace_back(&entry);
			continue;
		}

		for (auto space = tag.find(' '); space != std::string_view::npos; space = tag.find(' ', space + 1))
		{
			if (core::starts(tag.substr(space + 1), typed))
			{
				later.emplace_back(&entry);
				break;
			}
		}
	}

	const auto most_held = [](const auto* a, const auto* b)
	{
		return a->second != b->second ? a->second > b->second : core::icmp(a->first, b->first) < 0;
	};
	std::ranges::sort(leading, most_held);
	std::ranges::sort(later, most_held);

	constexpr size_t max_offers = 20;

	for (const auto* matches : {&leading, &later})
	{
		for (const auto* match : *matches)
		{
			if (result.size() == max_offers) return result;
			result.emplace_back(match->first);
		}
	}

	return result;
}

ui::word_completions complete_tag_at(const std::string_view text, const size_t caret, const tag_vocabulary& known)
{
	ui::word_completions result;
	if (caret > text.size()) return result;

	// The terms as parse_tag_actions reads them, to find the one the caret ends.
	auto pos = 0_z;

	while (pos < caret)
	{
		while (pos < text.size() && core::is_separator(text[pos])) ++pos;
		if (pos >= caret) return result;

		if (text[pos] == '-' || text[pos] == '!')
		{
			++pos;
			while (pos < text.size() && core::is_separator(text[pos])) ++pos;
		}

		if (pos < text.size() && text[pos] == '#') ++pos;

		const auto start = pos;
		auto quoted = false;
		auto closed = false;

		if (pos < text.size() && (text[pos] == '"' || text[pos] == '\''))
		{
			const auto quote = text[pos++];
			quoted = true;

			while (pos < text.size() && !closed)
			{
				const auto c = text[pos++];
				if (c != quote) continue;
				if (pos < text.size() && text[pos] == quote) ++pos;
				else closed = true;
			}
		}
		else
		{
			while (pos < text.size() && !core::is_separator(text[pos])) ++pos;
		}

		// Only the end of what is typed is completed: a completion in the middle of a word would leave the rest of
		// it after itself, and a closed quote has finished its tag.
		if (start <= caret && caret <= pos)
		{
			if (caret != pos || closed) return result;

			const auto word_start = quoted ? start + 1 : start;
			result.start = start;

			for (const auto& tag : tags_completing(text.substr(word_start, caret - word_start), known))
			{
				result.offers.emplace_back(quote_tag_action_literal(tag));
			}

			return result;
		}
	}

	return result;
}

void tags_view::parse_tags()
{
	_adds.clear();
	_removes.clear();

	for (const auto& [tag, positive] : parse_tag_actions(_tags))
	{
		if (positive) _adds.emplace_back(tag);
		else _removes.emplace_back(tag);
	}
}

bool tags_view::contains_action(const std::string_view tag, const bool positive) const
{
	const auto& list = positive ? _adds : _removes;
	return std::ranges::any_of(list, [tag](const std::string& t) { return core::icmp(t, tag) == 0; });
}

void tags_view::toggle_action(const std::string_view tag, const bool positive)
{
	auto actions = parse_tag_actions(_tags);

	const auto found = std::ranges::find_if(actions, [tag](const tag_action& action)
	{ return core::icmp(action.first, tag) == 0; });

	if (found == actions.end()) actions.emplace_back(tag, positive);
	else if (found->second == positive) actions.erase(found);
	else found->second = positive;

	_tags = serialize_tag_actions(actions);
	if (auto* const edit = find_panel_part<ui::multi_line_edit_control>(_panel, _edit)) edit->text(_tags);
	refresh();
	refresh_words();
}

void tags_view::refresh_words() const
{
	if (_word_refresh)
	{
		for (const auto& update : *_word_refresh) update();
	}
}

bool tags_view::can_run() const
{
	// A finished run leaves result rows, which describe what happened rather than what would happen.
	// Running those would report against a plan that no longer exists; editing the tag field or
	// changing the selection routes through refresh() and puts the view back into review.
	return !showing_results() && !_rows.empty() && (!_adds.empty() || !_removes.empty());
}

void tags_view::refresh()
{
	// The worker reports against the reviewed rows, so rebuilding them under it would repoint the
	// run at a different set of files.
	if (progress().active) return;
	// Every input to the plan routes here, so a change to one is also what leaves results mode.
	_showing_results = false;

	const auto& items = _state.selected_items();

	parse_tags();

	const tag_set add_tags(_adds);
	const tag_set remove_tags(_removes);
	const auto unchanged_color = ui::style::tone_text(ui::style::tone::muted);
	const auto changed_color = ui::style::tone_text(ui::style::tone::accent);

	std::vector<row_element_ptr> rows;
	rows.reserve(items.size());

	auto count = 0;
	auto changes = 0;

	for (const auto& i : items.items())
	{
		const auto md = i->metadata();

		tag_set result = md ? tag_set(md->tags) : tag_set{};
		const auto before = result.to_string();

		// Mirror the write order used when the edits are applied to the file.
		result.remove(remove_tags);
		result.add(add_tags);
		result.make_unique();

		const auto after = result.to_string();
		const auto changed = before != after;

		auto row = std::make_shared<row_element>(*this);
		row->_text[0] = std::string(i->name());
		row->_text[2] = changed ? after : std::string(tt.tags_unchanged.sv());
		row->_text_color[2] = changed ? changed_color : unchanged_color;
		if (changed) row->_icons[1] = icon_index::next;
		row->_work_index = count++;
		rows.emplace_back(row);

		if (changed) ++changes;
	}

	review_rows(std::move(rows));

	if (_adds.empty() && _removes.empty())
	{
		_status = std::string(tt.tags_nothing_to_do.sv());
	}
	else
	{
		// Count of rows the run would change, matching the "{count} {label}" status used by the
		// other guided tasks. tag_selected is a command label, not a count noun.
		_status = std::format("{} {}", changes, tt.changes);
	}

	// The tag field is what decides whether the run button answers, so editing it must refresh
	// command state; otherwise the button waits for an unrelated event such as a selection change.
	_state.invalidate_view(view_invalid::view_layout | view_invalid::controller | view_invalid::status |
	                       view_invalid::command_state);
}

void tags_view::run()
{
	if (!can_run() || progress().active) return;

	const auto& items = _state.selected_items();
	const auto item_list = items.items();
	const auto adds = _adds;

	begin_processing(item_list.size());
	const auto processing_generation = this->processing_generation();
	const auto cancel_source = processing_cancel_source();
	const auto review_status = _status;
	_status = std::string(tt.processing.sv());

	const auto results = make_run_status(*this, processing_generation, cancel_source, review_status);

	metadata_edits edits;
	edits.add_tags = tag_set(_adds);
	edits.remove_tags = tag_set(_removes);

	_state.modify_items(results, icon_index::tag, tt.tag_add_remove, item_list, edits, &_host);
	_state.recent_tags.add_items(adds);
}

view_bars tags_view::bars() const
{
	return task_view_bars({commands::tags_run});
}

std::function<ui::word_completions(std::string_view, size_t)> tags_view::tag_completion() const
{
	return [known = collection_tag_vocabulary(_state)](const std::string_view text, const size_t caret)
	{
		return complete_tag_at(text, caret, *known);
	};
}

view_controls_host& tags_view::controls(ui::frame& owner)
{
	_panel = std::make_unique<view_controls_host>(_state, _host);
	auto* const result = _panel.get();
	auto& frame = owner;

	const auto& items = _state.selected_items();
	auto selection_thumbnails = std::make_unique<ui::selection_thumbnails_control>(frame);
	selection_thumbnails->selection_async(items.thumbs(), items.size(), _state._async);

	constexpr size_t recommended_tag_limit = 20;

	_word_refresh = std::make_shared<ui::recommended_words_control::refresh_group::element_type>();

	const auto add_tag = [this](const std::string_view tag)
	{
		toggle_action(tag, true);
	};
	const auto remove_tag = [this](const std::string_view tag)
	{
		toggle_action(tag, false);
	};
	const auto is_add = [this](const std::string_view tag)
	{
		return contains_action(tag, true);
	};
	const auto is_remove = [this](const std::string_view tag)
	{
		return contains_action(tag, false);
	};

	std::vector<view_element_ptr> controls;
	controls.emplace_back(std::make_unique<view_info_element>(icon_index::tag, tt.tags_title, tt.tag_info));
	controls.emplace_back(std::move(selection_thumbnails));
	controls.emplace_back(std::make_unique<text_element>(format_plural_text(tt.tag_info_fmt, items)));
	controls.emplace_back(std::make_unique<divider_element>());
	controls.emplace_back(std::make_unique<text_element>(tt.tag_add_or_remove_label));
	// Issue #157: each tag typed is completed from the collection's tags.
	auto edit = std::make_unique<ui::multi_line_edit_control>(frame, _tags, 6, false, [this](const std::string_view)
	{
		refresh();
		refresh_words();
	}, true, tag_completion());
	_edit = edit->id();
	auto* const edit_raw = edit.get();
	controls.emplace_back(std::move(edit));
	controls.emplace_back(std::make_unique<text_element>(tt.help_tag_add_remove));

	// Interned, not views into setting.favorite_tags: that string is reassigned by the
	// options and favourite-tag commands, which do not rebuild these controls. Every favourite is
	// offered, however many: they wrap onto as many rows as they need, and the panel scrolls.
	_favorite_words.clear();

	for (const auto& part : core::split(setting.favorite_tags, true))
	{
		_favorite_words.emplace_back(core::cache(part).sv());
	}

	if (!_favorite_words.empty())
	{
		controls.emplace_back(std::make_unique<divider_element>());
		controls.emplace_back(std::make_unique<ui::title_control>(tt.tags_favorite_label));
		controls.emplace_back(
			std::make_unique<ui::recommended_words_control>(frame, _favorite_words, add_tag, is_add, _word_refresh));
	}

	controls.emplace_back(
		std::make_unique<link_element>(tt.configure_favorite_tags, _state.find_command(commands::favorite_tags)));

	_common_counts.clear();

	for (const auto& t : _state.item_index.distinct_tags())
	{
		++_common_counts[t.first];
	}

	_state.recent_tags.count_strings(_common_counts, 1000000);

	for (const auto& f : _favorite_words)
	{
		_common_counts.erase(f);
	}

	_common_words = top_map(_common_counts, recommended_tag_limit);

	if (!_common_words.empty())
	{
		controls.emplace_back(std::make_unique<divider_element>());
		controls.emplace_back(std::make_unique<ui::title_control>(tt.tags_common_label));
		controls.emplace_back(
			std::make_unique<ui::recommended_words_control>(frame, _common_words, add_tag, is_add, _word_refresh));
	}

	_existing_counts = _state.selected_tags();
	_existing_words = top_map(_existing_counts, recommended_tag_limit);

	if (!_existing_words.empty())
	{
		controls.emplace_back(std::make_unique<divider_element>());
		controls.emplace_back(std::make_unique<ui::title_control>(tt.tags_remove_label));
		controls.emplace_back(std::make_unique<ui::recommended_words_control>(frame, _existing_words, remove_tag,
		                                                                      is_remove, _word_refresh));
	}

	controls.emplace_back(std::make_unique<divider_element>());
	controls.emplace_back(std::make_unique<text_element>(tt.help_tag1));
	controls.emplace_back(std::make_unique<text_element>(tt.help_tag2));

	for (const auto& c : controls)
	{
		c->margin.cx = 8;
		c->margin.cy = 4;
	}

	result->_controls = std::move(controls);
	// The view exists to have tags typed into it, so it opens ready for typing.
	result->initial_focus = [edit_raw]
	{
		edit_raw->focus();
	};
	return *result;
}
