// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: A bulk change and its undo: the check that an item still holds what an edit leaves, read from the file just
// before a write; the batch write of a change or of its undo; and view_state's last bulk change, which follows its
// items as they move. Owned by docs/design.md#undoing-a-bulk-change.

#include "pch.h"
#include "model_bulk_change.h"
#include "model_index.h"
#include "files.h"

static bool holds_tag(const tag_set& tags, const std::string_view tag)
{
	for (auto i = 0; i < static_cast<int>(tags.size()); ++i)
		if (same_tag(tags[i], tag)) return true;
	return false;
}

static bool same_text(const std::string_view written, const core::cached held)
{
	return core::icmp(core::trim(written), core::trim(held.sv())) == 0;
}

bool holds_written(const metadata_edits& edits, const prop::item_metadata& md)
{
	// What this can compare is taken out; anything left is an edit it cannot see through.
	auto rest = edits;
	rest.add_tags.clear();
	rest.remove_tags.clear();
	rest.location_coordinate.reset();
	rest.remove_location_coordinate = false;
	rest.location_place.reset();
	rest.location_state.reset();
	rest.location_country.reset();
	rest.rating.reset();
	rest.remove_rating = false;
	rest.label.reset();
	if (rest.has_changes()) return false;

	const tag_set tags(md.tags.sv());

	for (auto i = 0; i < static_cast<int>(edits.add_tags.size()); ++i)
	{
		if (!holds_tag(tags, edits.add_tags[i])) return false;
	}

	for (auto i = 0; i < static_cast<int>(edits.remove_tags.size()); ++i)
	{
		const auto& removed = edits.remove_tags[i];
		if (!holds_tag(edits.add_tags, removed) && holds_tag(tags, removed)) return false;
	}

	if (edits.location_coordinate)
	{
		// Written as whole seconds of arc, so compared as they are written.
		const auto& written = *edits.location_coordinate;
		const auto& held = md.coordinate;
		if (!held.is_valid() ||
		    gps_coordinate::decimal_to_dms_str(written.latitude(), true) !=
		        gps_coordinate::decimal_to_dms_str(held.latitude(), true) ||
		    gps_coordinate::decimal_to_dms_str(written.longitude(), false) !=
		        gps_coordinate::decimal_to_dms_str(held.longitude(), false))
		{
			return false;
		}
	}
	else if (edits.remove_location_coordinate && md.coordinate.is_valid())
	{
		// A coordinate taken out is held while the item has none: docs/locations.md#places-from-nearby-photos.
		return false;
	}

	if (edits.location_place && !same_text(*edits.location_place, md.location_place)) return false;
	if (edits.location_state && !same_text(*edits.location_state, md.location_state)) return false;
	if (edits.location_country && !same_text(*edits.location_country, md.location_country)) return false;
	if (edits.rating && md.rating != std::clamp(*edits.rating, -1, 5)) return false;
	if (edits.remove_rating && md.rating != 0) return false;
	if (edits.label && !same_text(*edits.label, md.label)) return false;

	return true;
}

prop::item_metadata_ptr read_current_metadata(files& ff, const core::file_path path, const std::string_view xmp_name)
{
	const auto* const ft = files::file_type_from_name(path);
	if (!ft || !platform::exists(path)) return {};

	// A sidecar made since the index last read the item is read with it, as a write's own read-back finds it.
	auto sidecar = std::string(xmp_name);

	if (sidecar.empty())
	{
		const auto beside = path.extension(".xmp");
		if (platform::exists(beside)) sidecar = beside.name();
	}

	try
	{
		const auto scanned = ff.scan_file(path, false, ft, sidecar);
		if (scanned.success) return scanned.to_props();
	}
	catch (const std::exception& e)
	{
		// Unreadable is answered as unknown, which skips the item rather than writing over it unseen.
		core::log(__FUNCTION__, std::format("{}: {}", path.str(), e.what()));
	}

	return {};
}

batch_edit_spec bulk_change_write(const bulk_change_ptr& change, const bool undo)
{
	// Each item's place in the change, by path, made here on the UI thread and only read on the worker.
	using positions_t = core::hash_map<core::file_path, size_t, core::ihash, core::ieq>;
	positions_t by_path;
	for (size_t i = 0; i < change->items.size(); ++i) by_path.emplace(change->items[i].path, i);

	const auto find = [change, positions = std::make_shared<const positions_t>(std::move(by_path))](
						  const core::file_path path) -> const bulk_change_item*
	{
		const auto found = positions->find(path);
		return found == positions->end() ? nullptr : &change->items[found->second];
	};

	batch_edit_spec spec;
	spec.make_edits = [find, undo](const core::file_path path) -> std::optional<item_edits>
	{
		const auto* const item = find(path);
		if (!item) return std::nullopt;
		return item_edits{undo ? *item->undo : *item->written, {}};
	};
	spec.still_as_reviewed = [find, undo](files& ff, const core::file_path path, const std::string_view xmp_name)
	{
		const auto* const item = find(path);
		if (!item) return false;
		const auto md = read_current_metadata(ff, path, xmp_name);
		// Before the change an item holds what its undo leaves, and after it, what the change wrote.
		return md && holds_written(undo ? *item->written : *item->undo, *md);
	};
	spec.process_type = df::process_items_type::can_save_metadata;
	spec.encode_params.jpeg_save_quality = setting.jpeg_save_quality;
	spec.changes_presentation = std::ranges::any_of(change->items, [undo](const bulk_change_item& item)
	{ return (undo ? item.undo : item.written)->changes_presentation(); });
	spec.change_icon = undo ? icon_index::undo : change->icon;
	spec.change_title = undo ? std::format("{}: {}", tt.platform_text.menu_undo, change->what) : change->what;
	return spec;
}

bulk_change_ptr bulk_change_of(const bulk_change& change, const std::vector<core::file_path>& kept)
{
	const core::hash_set<core::file_path, core::ihash, core::ieq> keep(kept.begin(), kept.end());
	auto result = std::make_shared<bulk_change>();
	result->id = change.id;
	result->icon = change.icon;
	result->what = change.what;
	result->view = change.view;

	for (const auto& item : change.items)
		if (keep.contains(item.path)) result->items.emplace_back(item);

	if (result->items.empty()) return {};
	return result;
}

bulk_change_ptr bulk_change_moved(const bulk_change& change, const moved_paths& moved_to)
{
	auto result = std::make_shared<bulk_change>(change);

	for (auto& item : result->items)
		if (const auto found = moved_to.find(item.path); found != moved_to.end()) item.path = found->second;

	return result;
}

df::item_elements view_state::bulk_change_items(const bulk_change& change) const
{
	const auto listed = existing_items();
	df::item_elements result;
	result.reserve(change.items.size());

	for (const auto& item : change.items)
	{
		if (auto found = listed.find(item.path))
		{
			result.emplace_back(std::move(found));
			continue;
		}

		auto indexed = item_index.find_item(item.path);
		if (!indexed.ft) indexed.ft = files::file_type_from_name(item.path);
		result.emplace_back(std::make_shared<df::item_element>(item.path, indexed));
	}

	return result;
}

void view_state::keep_bulk_change(bulk_change_ptr change)
{
	_bulk_change = std::move(change);
	invalidate_view(view_invalid::command_state | view_invalid::status);
}

uint64_t view_state::run_bulk_change(const df::results_ptr& results, bulk_change change, const df::item_elements& items,
                                     const view_host_base_ptr& view)
{
	// UI thread only, as every bulk change is made there.
	static uint64_t made = 0;
	change.id = ++made;
	const auto id = change.id;
	const auto planned = std::make_shared<const bulk_change>(std::move(change));
	auto spec = bulk_change_write(planned, false);
	spec.finished = [this, planned](const std::vector<core::file_path>& written, const std::vector<core::file_path>&)
	{
		// A change that wrote nothing leaves the last one to be undone.
		if (auto kept = bulk_change_of(*planned, written)) keep_bulk_change(std::move(kept));
	};
	modify_items(results, items, spec, view);
	return id;
}

void view_state::undo_bulk_change(const df::results_ptr& results, const view_host_base_ptr& view)
{
	const auto change = _bulk_change;

	if (!change)
	{
		results->complete();
		return;
	}

	auto spec = bulk_change_write(change, true);
	spec.finished =
		[this, change](const std::vector<core::file_path>& written, const std::vector<core::file_path>& skipped)
	{
		if (_bulk_change != change) return;

		// What was put back, and what was skipped as changed since, are done with; what the undo never reached is not.
		core::hash_set<core::file_path, core::ihash, core::ieq> done(written.begin(), written.end());
		done.insert(skipped.begin(), skipped.end());
		std::vector<core::file_path> left;

		for (const auto& item : change->items)
			if (!done.contains(item.path)) left.emplace_back(item.path);

		keep_bulk_change(bulk_change_of(*change, left));
	};
	modify_items(results, bulk_change_items(*change), spec, view);
}
