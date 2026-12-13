// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Shared preview and processing view for batch conversion, metadata, and date tools.

#include "pch.h"
#include "model.h"
#include "model_index.h"
#include "view_batch.h"
#include "ui_controls.h"

static std::string convert_extension()
{
	if (setting.convert.to_png) return ".png";
	if (setting.convert.to_webp) return ".webp";
	if (setting.convert.to_jxl) return ".jxl";
	if (setting.convert.to_avif) return ".avif";
	return ".jpg";
}

// The formats are a radio group: choosing one clears the others.
static void choose_convert_format(const bool& chosen)
{
	for (auto* const format : {&setting.convert.to_jpeg, &setting.convert.to_png, &setting.convert.to_webp,
	                           &setting.convert.to_jxl, &setting.convert.to_avif})
	{
		if (format != &chosen) *format = false;
	}
}

int convert_max_side(const sizei dimensions, const int max_side)
{
	if (max_side <= 0) return 0;
	const auto known = dimensions.cx > 0 && dimensions.cy > 0;
	return known && std::max(dimensions.cx, dimensions.cy) <= max_side ? 0 : max_side;
}

struct agreed_date_row
{
	std::string_view label;
	std::string value;
	std::string_view source;
};

// A read-only report of the date an item holds now, and the tag it came from. Stated only where
// every selected item agrees on both: a set carrying two answers has no single one to state, and
// inventing one would be worse than saying nothing.
static std::optional<agreed_date_row> agreed_date(const df::item_set& items, const std::string_view label,
                                                  const prop::date_concept kind)
{
	if (items.is_empty()) return {};

	core::date_t value;
	auto source = prop::date_source::none;
	auto first = true;

	for (const auto& item : items.items())
	{
		const auto md = item->metadata();
		const auto item_value = md ? md->dates.resolve(kind) : core::date_t{};
		const auto item_source = md ? md->dates.resolved_source(kind) : prop::date_source::none;

		if (first)
		{
			value = item_value;
			source = item_source;
			first = false;
		}
		else if (value != item_value || source != item_source)
		{
			return {};
		}
	}

	if (!value.is_valid()) return {};
	return agreed_date_row{label, platform::format_date_time(value), prop::date_source_name(source)};
}

// Offer the built-in genres that suit the selected media, merged with the genres already present
// in the collection so an established vocabulary is never hidden behind the built-in list.
static std::vector<std::string> genre_suggestions(const view_state& s, const df::item_set& items)
{
	auto kinds = genre_kind::none;

	for (const auto& i : items.items())
	{
		const auto ft = i->file_type();
		if (ft->has_trait(file_traits::music_metadata)) kinds |= genre_kind::audio;
		if (ft->has_trait(file_traits::video_metadata)) kinds |= genre_kind::video;
		if (ft->has_trait(file_traits::photo_metadata)) kinds |= genre_kind::photo;
	}

	if (kinds == genre_kind::none) kinds = genre_kind::any;

	auto result = tt.known_genres(kinds);

	for (auto&& genre : tt.add_translate_text(s.item_index.distinct_genres(), "genre"))
	{
		result.emplace_back(std::move(genre));
	}

	std::ranges::sort(result, core::iless());
	result.erase(std::ranges::unique(result, core::ieq()).begin(), result.end());
	return result;
}

std::array<text_t, review_list::max_col_count> batch_tool_view::col_titles()
{
	if (_mode == batch_tool_mode::convert) return {tt.source, tt.destination, tt.changes, {}};
	// Whether a field's value is added or replaced is the action each row takes; the Status column a finished
	// run adds is what happened.
	if (_mode == batch_tool_mode::metadata) return {tt.file, tt.changes, tt.action, {}};
	// Adjust dates changes Original, and the source column makes mixed provenance visible before the
	// shift: a set where one file resolves from DateTimeOriginal and another from the file stamp is
	// not a set the same shift means the same thing to.
	return {tt.file, tt_prep(tt.prop_name_original.sv()), tt.after, tt_prep(tt.source.sv())};
}

std::string_view batch_tool_view::title()
{
	const auto text = _mode == batch_tool_mode::convert    ? tt.command_convert_or_resize.sv()
	                  : _mode == batch_tool_mode::metadata ? tt.command_edit_metadata.sv()
	                                                       : tt.command_adjust_date.sv();
	_title = std::format("{}: {}", core::app_name(), text);
	return _title;
}

// Refresh comes first: it re-plans from what is on disk, and it is the only way back to a review
// once a run has left its results.
view_bars batch_tool_view::bars() const
{
	return task_view_bars({commands::tool_refresh, commands::tool_run});
}

// Toolbar text, so it names the operation without the dialog-button accelerator marker.
text_t batch_tool_view::run_text() const
{
	if (_mode == batch_tool_mode::convert) return tt.command_convert;
	if (_mode == batch_tool_mode::metadata) return tt.command_update_metadata;
	return tt.command_adjust_date;
}

std::string_view batch_tool_view::operation_name() const
{
	// View into the persistent text table, not into a text_t copy.
	if (_mode == batch_tool_mode::convert) return tt.command_convert.sv();
	if (_mode == batch_tool_mode::metadata) return tt.command_update_metadata.sv();
	return tt.command_adjust_date.sv();
}

void batch_tool_view::activate(const sizei extent)
{
	review_list::activate(extent);
	refresh();
}

void batch_tool_view::deactivate()
{
	abandon_processing();
	_rows.clear();
	_convert_plan.clear();
	_plan_valid = false;
	_reviewing = false;
	++_plan_generation;
	_row_names.clear();
	_status.clear();
	_showing_results = false;
	// The next use starts from its own selection, so a date chosen for the previous selection must
	// not survive as the starting date for a different set of items.
	_original_start = {};
	_new_start = {};
	_new_start_seeded = false;
	// The next opening fills Edit metadata's fields from its own selection.
	_metadata_seeded = false;
	_metadata_seeded_for.clear();
	_metadata_mixed.clear();
	_focus_description = false;
}

metadata_edits batch_tool_view::metadata_changes() const
{
	metadata_edits edits;
	if (setting.set_title) edits.title = _metadata_title;
	if (setting.set_comment) edits.comment = _metadata_comment;
	if (setting.set_synopsis) edits.synopsis = _metadata_synopsis;
	if (setting.set_rating) edits.rating = _metadata_rating;
	if (setting.set_year) edits.year = _metadata_year;
	if (setting.set_original) edits.date_original = _metadata_date_original;
	if (setting.set_created) edits.date_created = _metadata_date_created;
	if (setting.set_episode) edits.episode = _metadata_episode;
	if (setting.set_season) edits.season = _metadata_season;
	if (setting.set_track) edits.track_num = _metadata_track;
	if (setting.set_disk) edits.disk_num = _metadata_disk;
	if (setting.set_artist) edits.artist = setting.artist;
	if (setting.set_caption) edits.description = setting.caption;
	if (setting.set_album) edits.album = setting.album;
	if (setting.set_album_artist) edits.album_artist = setting.album_artist;
	if (setting.set_genre) edits.genre = setting.genre;
	if (setting.set_tv_show) edits.show = setting.tv_show;
	if (setting.set_copyright_notice) edits.copyright_notice = setting.copyright_notice;
	if (setting.set_copyright_creator) edits.copyright_creator = setting.copyright_creator;
	if (setting.set_copyright_source) edits.copyright_source = setting.copyright_source;
	if (setting.set_copyright_credit) edits.copyright_credit = setting.copyright_credit;
	if (setting.set_copyright_url) edits.copyright_url = setting.copyright_url;
	return edits;
}

void batch_tool_view::seed_metadata_fields()
{
	if (_mode != batch_tool_mode::metadata) return;

	const auto& items = _state.selected_items();
	std::vector<core::file_path> selection;
	selection.reserve(items.size());
	for (const auto& item : items.items()) selection.emplace_back(item->path());
	if (_metadata_seeded && selection == _metadata_seeded_for) return;

	// Opening fills every field afresh; a new selection refills only the fields not typed into since.
	const auto opening = !_metadata_seeded;
	_metadata_seeded = true;
	_metadata_seeded_for = std::move(selection);
	_metadata_mixed.clear();

	std::vector<prop::item_metadata_const_ptr> metadata;
	metadata.reserve(items.size());
	for (const auto& item : items.items()) metadata.emplace_back(item->metadata());

	// What every selected item holds, an item holding nothing holding the empty value. Where two differ the field
	// holds nothing: inventing one of the answers would be worse than saying they differ. A field filled afresh is
	// out of the run - its box clear - until it is changed.
	const auto fill = [&](auto& value, auto& seeded, bool& in_run, const auto& of)
	{
		using value_type = std::remove_cvref_t<decltype(value)>;
		if (!opening && !(value == seeded)) return;

		std::optional<value_type> held;
		auto differ = false;

		for (const auto& md : metadata)
		{
			auto v = md ? value_type(of(*md)) : value_type{};
			if (!held) held = std::move(v);
			else if (!(*held == v))
			{
				differ = true;
				break;
			}
		}

		value = differ || !held ? value_type{} : std::move(*held);
		seeded = value;
		in_run = false;
		if (differ) _metadata_mixed.emplace_back(&value);
	};

	// The picker cannot show an empty date, so a selection holding none, or two, starts from today.
	const auto fill_date = [&](core::date_t& value, core::date_t& seeded, bool& in_run, const prop::date_concept kind)
	{
		if (!opening && !(value == seeded)) return;

		std::optional<core::date_t> held;
		auto differ = false;

		for (const auto& md : metadata)
		{
			const auto v = md ? md->dates.resolve(kind) : core::date_t{};
			if (!held) held = v;
			else if (!(*held == v))
			{
				differ = true;
				break;
			}
		}

		value = !differ && held && held->is_valid() ? *held : core::utc_now();
		seeded = value;
		in_run = false;
	};

	const auto text = [](core::cached prop::item_metadata::* const field)
	{
		return [field](const prop::item_metadata& md)
		{
			return (md.*field).sv();
		};
	};

	auto& s = _metadata_seed;
	fill(_metadata_title, s.title, setting.set_title, text(&prop::item_metadata::title));
	fill(_metadata_comment, s.comment, setting.set_comment, text(&prop::item_metadata::comment));
	fill(_metadata_synopsis, s.synopsis, setting.set_synopsis, text(&prop::item_metadata::synopsis));
	fill(setting.artist, s.artist, setting.set_artist, text(&prop::item_metadata::artist));
	fill(setting.caption, s.caption, setting.set_caption, text(&prop::item_metadata::description));
	fill(setting.album, s.album, setting.set_album, text(&prop::item_metadata::album));
	fill(setting.album_artist, s.album_artist, setting.set_album_artist, text(&prop::item_metadata::album_artist));
	fill(setting.genre, s.genre, setting.set_genre, text(&prop::item_metadata::genre));
	fill(setting.tv_show, s.show, setting.set_tv_show, text(&prop::item_metadata::show));
	fill(setting.copyright_notice, s.copyright_notice, setting.set_copyright_notice,
	     text(&prop::item_metadata::copyright_notice));
	fill(setting.copyright_creator, s.copyright_creator, setting.set_copyright_creator,
	     text(&prop::item_metadata::copyright_creator));
	fill(setting.copyright_source, s.copyright_source, setting.set_copyright_source,
	     text(&prop::item_metadata::copyright_source));
	fill(setting.copyright_credit, s.copyright_credit, setting.set_copyright_credit,
	     text(&prop::item_metadata::copyright_credit));
	fill(setting.copyright_url, s.copyright_url, setting.set_copyright_url, text(&prop::item_metadata::copyright_url));
	fill(_metadata_rating, s.rating, setting.set_rating,
	     [](const prop::item_metadata& md) { return static_cast<int>(md.rating); });
	fill(_metadata_year, s.year, setting.set_year,
	     [](const prop::item_metadata& md) { return static_cast<int>(md.year); });
	fill(_metadata_season, s.season, setting.set_season,
	     [](const prop::item_metadata& md) { return static_cast<int>(md.season); });
	fill(_metadata_episode, s.episode, setting.set_episode, [](const prop::item_metadata& md) { return md.episode; });
	fill(_metadata_track, s.track, setting.set_track, [](const prop::item_metadata& md) { return md.track; });
	fill(_metadata_disk, s.disk, setting.set_disk, [](const prop::item_metadata& md) { return md.disk; });
	fill_date(_metadata_date_original, s.date_original, setting.set_original, prop::date_concept::original);
	fill_date(_metadata_date_created, s.date_created, setting.set_created, prop::date_concept::created);
}

void batch_tool_view::refresh_convert()
{
	// Deciding a destination means asking the filesystem whether it is already taken, once per
	// selected item. That is a worker's job: on a network or sleeping destination it is the
	// difference between a responsive panel and a frozen one.
	const auto sources = snapshot_convert_sources(_state.selected_items());
	const auto write_folder = core::folder_path(setting.write_folder);
	const auto extension = convert_extension();
	const auto policy = setting.convert.collision;
	const auto generation = ++_plan_generation;
	_plan_valid = false;
	_reviewing = true;
	_convert_plan.clear();
	_status = std::string(tt.analyzing.sv());

	auto publish = _scope.guard([this, generation](std::vector<convert_item_plan> plan)
	{
		if (generation != _plan_generation) return;
		_convert_plan = std::move(plan);
		_plan_valid = true;
		_reviewing = false;
		describe_convert_plan();
	});

	_state.queue_async(async_queue::work,
	                   [&s = _state, publish = std::move(publish), sources, write_folder, extension, policy]
	{
		auto plan = plan_convert_outputs(write_folder, sources, extension, policy);
		s.queue_ui([publish, plan = std::move(plan)]() mutable { publish(std::move(plan)); });
	});
}

void batch_tool_view::describe_convert_plan()
{
	const auto& items = _state.selected_items();
	std::vector<row_element_ptr> rows;
	rows.reserve(_convert_plan.size());
	_row_names.clear();
	_row_names.reserve(_convert_plan.size());
	const auto error_color = ui::style::tone_text(ui::style::tone::failed);
	const auto resolved_color = ui::style::tone_text(ui::style::tone::caution);
	int order = 0;
	int collisions = 0;
	for (const auto& entry : _convert_plan)
	{
		auto row = std::make_shared<row_element>(*this);
		row->_text[0] = entry.source.path.pack();
		row->_text[1] = entry.destination.pack();
		const auto dimensions = entry.source.dimensions;
		const auto max_side = setting.convert.limit_dimension ? setting.convert.max_side : 0;
		const auto scale = max_side > 0 && std::max(dimensions.cx, dimensions.cy) > max_side
		                       ? core::scale_dimensions(dimensions, max_side, true)
		                       : dimensions;

		if (entry.collides) ++collisions;

		if (entry.skipped)
		{
			row->_text[2] = std::string(tt.collision_skip.sv());
			row->_text_color[2] = resolved_color;
		}
		else if (entry.renamed_to_avoid_collision)
		{
			row->_text[2] = std::string(tt.collision_rename.sv());
			row->_text_color[2] = resolved_color;
		}
		else if (entry.collides)
		{
			// The row states the outcome, never a question: Replace names the overwrite, and an
			// unresolved collision names only the fact so the policy control remains the one place
			// the user chooses what to do about it.
			const auto replacing = setting.convert.collision == collision_policy::replace;
			row->_text[2] = std::string(replacing ? tt.collision_replace.sv() : tt.collision_exists.sv());
			row->_text_color[2] = replacing ? resolved_color : error_color;
		}
		else
		{
			row->_text[2] = std::format("{}x{} {}", scale.cx, scale.cy, convert_extension());
		}

		row->_work_index = order++;
		rows.emplace_back(row);
		_row_names.emplace_back(entry.destination.name());
	}
	review_rows(std::move(rows));
	_status = collisions > 0 ? std::format("{}   {}", format_plural_text(tt.convert_info_fmt, items),
	                                       format_collision_summary(setting.convert.collision, collisions))
	                         : format_plural_text(tt.convert_info_fmt, items);

	append_blocked_reason();
	_state.invalidate_view(view_invalid::view_layout | view_invalid::controller | view_invalid::status |
	                       view_invalid::command_state);
}

void batch_tool_view::refresh_metadata()
{
	const auto& items = _state.selected_items();

	// The date picker cannot show an empty date, so an untouched control displays today while an
	// unset value would be written. Seed the value that the control already shows so the preview,
	// the control and the written date agree.
	if (!_metadata_date_original.is_valid()) _metadata_date_original = core::utc_now();
	if (!_metadata_date_created.is_valid()) _metadata_date_created = core::utc_now();

	std::vector<std::string_view> fields;
	if (setting.set_title) fields.emplace_back(tt.prop_name_title.sv());
	if (setting.set_comment) fields.emplace_back(tt.prop_name_comment.sv());
	if (setting.set_synopsis) fields.emplace_back(tt.prop_name_synopsis.sv());
	if (setting.set_rating) fields.emplace_back(tt.prop_name_rating.sv());
	if (setting.set_year) fields.emplace_back(tt.prop_name_year.sv());
	if (setting.set_original) fields.emplace_back(tt.prop_name_original.sv());
	if (setting.set_created) fields.emplace_back(tt.prop_name_created.sv());
	if (setting.set_episode) fields.emplace_back(tt.prop_name_episode.sv());
	if (setting.set_season) fields.emplace_back(tt.prop_name_season.sv());
	if (setting.set_track) fields.emplace_back(tt.prop_name_track.sv());
	if (setting.set_disk) fields.emplace_back(tt.prop_name_disk.sv());
	if (setting.set_artist) fields.emplace_back(tt.prop_name_artist.sv());
	if (setting.set_caption) fields.emplace_back(tt.prop_name_description.sv());
	if (setting.set_album) fields.emplace_back(tt.prop_name_album.sv());
	if (setting.set_album_artist) fields.emplace_back(tt.album_artist.sv());
	if (setting.set_genre) fields.emplace_back(tt.prop_name_genre.sv());
	if (setting.set_tv_show) fields.emplace_back(tt.prop_name_show.sv());
	if (setting.set_copyright_notice) fields.emplace_back(tt.copyright_notice.sv());
	if (setting.set_copyright_creator) fields.emplace_back(tt.copyright_creator.sv());
	if (setting.set_copyright_source) fields.emplace_back(tt.copyright_source.sv());
	if (setting.set_copyright_credit) fields.emplace_back(tt.copyright_credit.sv());
	if (setting.set_copyright_url) fields.emplace_back(tt.copyright_url.sv());
	const auto field_text = core::combine(fields, ", ", false);
	std::vector<row_element_ptr> rows;
	_row_names.clear();
	_row_names.reserve(items.size());
	const auto warning_color = ui::style::tone_text(ui::style::tone::caution);
	int order = 0;
	for (const auto& item : items.items())
	{
		auto row = std::make_shared<row_element>(*this);
		row->_text[0] = item->path().pack();
		row->_text[1] = field_text;
		const auto md = item->metadata();
		const auto overwrites = md && ((setting.set_title && !prop::is_null(md->title)) ||
		                               (setting.set_comment && !prop::is_null(md->comment)) ||
		                               (setting.set_synopsis && !prop::is_null(md->synopsis)) ||
		                               (setting.set_rating && md->rating != 0) || (setting.set_year && md->year != 0) ||
		                               (setting.set_original && md->dates.original().is_valid()) ||
		                               (setting.set_created && md->dates.created().is_valid()) ||
		                               (setting.set_episode && (md->episode.x != 0 || md->episode.y != 0)) ||
		                               (setting.set_season && md->season != 0) ||
		                               (setting.set_track && (md->track.x != 0 || md->track.y != 0)) ||
		                               (setting.set_disk && (md->disk.x != 0 || md->disk.y != 0)) ||
		                               (setting.set_artist && !prop::is_null(md->artist)) ||
		                               (setting.set_caption && !prop::is_null(md->description)) ||
		                               (setting.set_album && !prop::is_null(md->album)) ||
		                               (setting.set_album_artist && !prop::is_null(md->album_artist)) ||
		                               (setting.set_genre && !prop::is_null(md->genre)) ||
		                               (setting.set_tv_show && !prop::is_null(md->show)) ||
		                               (setting.set_copyright_notice && !prop::is_null(md->copyright_notice)) ||
		                               (setting.set_copyright_creator && !prop::is_null(md->copyright_creator)) ||
		                               (setting.set_copyright_source && !prop::is_null(md->copyright_source)) ||
		                               (setting.set_copyright_credit && !prop::is_null(md->copyright_credit)) ||
		                               (setting.set_copyright_url && !prop::is_null(md->copyright_url)));
		row->_text[2] = overwrites ? std::string(tt.collision_replace.sv()) : std::string(tt.update.sv());
		if (overwrites) row->_text_color[2] = warning_color;
		row->_work_index = order++;
		rows.emplace_back(row);
		_row_names.emplace_back(item->path().name());
	}
	review_rows(std::move(rows));
	_status = format_plural_text(tt.edit_metadata_fmt, items);
}

void batch_tool_view::update_date_start()
{
	const auto& items = _state.selected_items();
	_original_start = {};
	for (const auto& item : items.items())
	{
		const auto date = item->media_created();
		if (date.is_valid() && (!_original_start.is_valid() || date < _original_start)) _original_start = date;
	}

	// Seed once. The picker cannot show an empty date, so an unseeded control would display today
	// while a different date was written. Re-seeding on every refresh would instead discard a date
	// the user chose but that is not a valid capture date, silently running something else.
	if (!_new_start_seeded)
	{
		_new_start = _original_start.is_valid() ? _original_start : core::utc_now();
		_new_start_seeded = true;
	}
}

void batch_tool_view::refresh_dates()
{
	const auto& items = _state.selected_items();
	update_date_start();
	std::vector<row_element_ptr> rows;
	_row_names.clear();
	_row_names.reserve(items.size());
	int order = 0;
	for (const auto& item : items.items())
	{
		auto row = std::make_shared<row_element>(*this);
		const auto original = item->media_created();
		const auto adjusted = adjusted_item_date(original, _new_start, _original_start);
		row->_text[0] = item->path().pack();
		row->_text[1] = platform::format_date_time(original);
		row->_text[2] = platform::format_date_time(adjusted);
		row->_text[3] = std::string(adjust_date_source_name(item->metadata()));
		// The dates sort by when they are, not by how they read; an item with no date has no key, and follows.
		if (original.is_valid()) row->_keys[1] = original.to_int64();
		if (adjusted.is_valid()) row->_keys[2] = adjusted.to_int64();
		row->_work_index = order++;
		rows.emplace_back(row);
		_row_names.emplace_back(item->path().name());
	}
	review_rows(std::move(rows));
	_status = format_plural_text(tt.adjust_date_info_fmt, items);
}

void batch_tool_view::append_blocked_reason()
{
	// A dimmed Run is only honest if the view says what would make it work. One answer, appended
	// after whatever the mode already stated about scope.
	if (const auto blocked = run_blocked_reason(); !blocked.empty() && !_status.contains(blocked))
	{
		if (!_status.empty()) _status += "   ";
		_status += blocked;
	}
}

void batch_tool_view::refresh()
{
	// The worker holds indexes into the reviewed plan, so re-planning under it would repoint the
	// rows a running job is reporting against.
	if (progress().active) return;
	// Every settings control routes here, so a change to the plan inputs is also what leaves results
	// mode. The finished run described the old settings and would be read as describing the new ones.
	_showing_results = false;

	// Convert plans on a worker and publishes its own rows, status and invalidation when it lands.
	if (_mode == batch_tool_mode::convert)
	{
		refresh_convert();
		_state.invalidate_view(view_invalid::status | view_invalid::command_state);
		return;
	}

	if (_mode == batch_tool_mode::metadata)
	{
		seed_metadata_fields();
		refresh_metadata();
	}
	else refresh_dates();

	append_blocked_reason();
	_state.invalidate_view(view_invalid::view_layout | view_invalid::controller | view_invalid::status |
	                       view_invalid::command_state);
}

void batch_tool_view::refresh_encode_settings()
{
	if (progress().active) return;

	// Results describe destinations that now exist, so returning to review has to re-plan against
	// what is on disk rather than redraw a plan the run has already invalidated.
	if (_mode != batch_tool_mode::convert || showing_results() || !_plan_valid)
	{
		refresh();
		return;
	}

	describe_convert_plan();
}

// The statuses are in plan order, which is the order the rows were built in, so each lands on its own row
// however the list was sorted meanwhile.
void batch_tool_view::show_run_results(const std::vector<item_status>& statuses, const std::string_view error)
{
	std::vector<view_operation_result> outcomes;
	outcomes.reserve(statuses.size());

	for (size_t i = 0; i < statuses.size(); ++i)
	{
		outcomes.emplace_back(i < _row_names.size() ? _row_names[i] : std::string{}, statuses[i]);
	}

	show_results(statuses);

	// The counts state what the run did; the first error states why a row failed, which a red row
	// alone cannot.
	_status = conclude_run(format_operation_summary(outcomes), std::string(error), {});
}

batch_tool_view::run_results batch_tool_view::finish_run(const size_t generation,
                                                         std::shared_ptr<detach_file_handles> detach, std::string title)
{
	return _scope.guard([this, generation, detach = std::move(detach),
	                     title = std::move(title)](const std::vector<item_status>& statuses, const std::string& fatal,
	                                               const std::string& first_error, session_change change)
	{
		// The files changed whether or not this run's review is still on screen.
		_state.record_change(change.icon, change.what, std::move(change.paths));

		if (!is_processing_generation(generation)) return;
		end_processing();

		// A fault that stopped everything before any row was attempted has no per-row story to
		// tell, so the review is left as it was rather than filled with statuses nothing earned.
		if (!fatal.empty())
		{
			_status = fatal;
			_state.invalidate_view(view_invalid::status | view_invalid::command_state);
			const auto dlg = make_dlg(_host.owner());
			dlg->show_message(icon_index::error, title, fatal);
			return;
		}

		show_run_results(statuses, first_error);
	});
}

std::function<void(size_t, size_t)> batch_tool_view::reach_run_row(const size_t generation)
{
	return _scope.guard([this, generation](const size_t plan_index, const size_t tried)
	{
		if (is_processing_generation(generation)) processing_work_item(plan_index, tried);
	});
}

void batch_tool_view::queue_run_results(const view_state& s, const run_results& finished,
                                        std::vector<item_status> statuses, std::string fatal, std::string first_error,
                                        session_change change)
{
	s.queue_ui([finished, statuses = std::move(statuses), fatal = std::move(fatal),
	            first_error = std::move(first_error), change = std::move(change)]() mutable
	{ finished(std::move(statuses), std::move(fatal), std::move(first_error), std::move(change)); });
}

std::string batch_tool_view::run_blocked_reason() const
{
	// While a run is in flight, or before there is anything to review, the toolbar already states
	// the situation; naming a settings problem on top of that would be noise.
	if (progress().active || _rows.empty()) return {};
	if (showing_results()) return std::string(tt.run_needs_refresh.sv());

	if (_mode == batch_tool_mode::convert)
	{
		// The plan is still being computed, so nothing is wrong yet and there is nothing to name.
		if (!_plan_valid) return {};
		if (core::folder_path(setting.write_folder).is_empty()) return std::string(tt.convert_folder_required.sv());
		if (setting.convert.limit_dimension && setting.convert.max_side < 1)
			return std::string(tt.convert_dimension_required.sv());

		// Only Block Run refuses the run; the other policies resolve the collision.
		const auto collisions = static_cast<int>(
			std::ranges::count_if(_convert_plan, [](const auto& item) { return item.collides; }));
		if (setting.convert.collision == collision_policy::block_run && collisions > 0)
			return format_collision_summary(collision_policy::block_run, collisions);

		// Every row resolved to Skip, so running would write nothing at all.
		const auto skipped = static_cast<int>(
			std::ranges::count_if(_convert_plan, [](const auto& item) { return item.skipped; }));
		if (skipped == static_cast<int>(_convert_plan.size()))
			return format_collision_summary(collision_policy::skip, skipped);

		return {};
	}

	if (_mode == batch_tool_mode::metadata)
		return metadata_changes().has_changes() ? std::string{} : std::string(tt.metadata_fields_required.sv());

	return _new_start.is_valid() ? std::string{} : std::string(tt.adjust_date_required.sv());
}

bool batch_tool_view::can_run() const
{
	if (progress().active || _rows.empty()) return false;
	// The rows on screen describe a plan the worker has already superseded.
	if (_mode == batch_tool_mode::convert && !_plan_valid) return false;
	return run_blocked_reason().empty();
}

void batch_tool_view::run()
{
	if (!can_run()) return;
	if (_mode == batch_tool_mode::convert) run_convert();
	else if (_mode == batch_tool_mode::metadata) run_metadata();
	else run_dates();
}

void batch_tool_view::run_convert()
{
	struct convert_request
	{
		size_t plan_index = 0;
		core::file_path source;
		core::file_path destination;
		core::cached xmp;
		// The review found this destination occupied and the policy said to replace it. Every other row
		// was reviewed as free, so anything now in its way is a file the user never saw.
		bool replaces_existing = false;
		// What the review saw at that destination. Replace was agreed to for that file, not for one
		// edited or swapped in since.
		platform::file_attributes_t destination_fi;
		// The longest side this row is written at, or 0 to keep its size.
		int max_side = 0;
	};
	const auto max_side = setting.convert.limit_dimension ? setting.convert.max_side : 0;
	std::vector<convert_request> requests;
	requests.reserve(_convert_plan.size());
	std::vector<item_status> statuses(_convert_plan.size(), item_status::ignore);
	for (size_t index = 0; index < _convert_plan.size(); ++index)
	{
		const auto& entry = _convert_plan[index];
		// Skip resolved the collision by leaving the existing file alone; its destination still
		// names that file, so converting the row would overwrite what the review said to keep.
		if (entry.skipped) continue;
		// Nothing has been attempted yet, so a row the run never reaches reports itself as not run.
		statuses[index] = item_status::cancel;
		requests.emplace_back(index, entry.source.path, entry.destination, entry.source.xmp,
		                      entry.collides && !entry.renamed_to_avoid_collision, entry.destination_fi,
		                      convert_max_side(entry.source.dimensions, max_side));
	}
	const auto title = std::string(tt.command_convert_or_resize.sv());
	const auto jpeg_quality = setting.convert.jpeg_quality;
	const auto webp_quality = setting.convert.webp_quality;
	const auto webp_lossless = setting.convert.webp_lossless;
	const auto jxl_quality = setting.convert.jxl_quality;
	const auto jxl_lossless = setting.convert.jxl_lossless;
	const auto avif_quality = setting.convert.avif_quality;
	const auto avif_lossless = setting.convert.avif_lossless;
	const auto write_folder = core::folder_path(setting.write_folder);
	// Releasing the displayed file's handles can pump messages, and a Close handled in there leaves
	// this view. A run started after that would write files with nothing on screen to show it.
	const auto generation_before_detach = processing_generation();
	const auto detach = std::make_shared<detach_file_handles>(_state);
	if (processing_generation() != generation_before_detach) return;
	begin_processing(requests.size());
	const auto generation = processing_generation();
	const auto cancel_source = processing_cancel_source();
	const auto cancel_version = cancel_source->load();
	_status = std::string(tt.processing.sv());
	_state.queue_async(async_queue::work,
	                   [&s = _state, reached = reach_run_row(generation),
	                    finished = finish_run(generation, detach, title), requests = std::move(requests),
	                    statuses = std::move(statuses), cancel_source, cancel_version, jpeg_quality, webp_quality,
	                    webp_lossless, jxl_quality, jxl_lossless, avif_quality, avif_lossless, write_folder,
	                    title]() mutable
	{
		std::string fatal;
		std::string first_error;
		auto wrote_anything = false;
		session_change change{icon_index::convert, title, {}};
		try
		{
			files ff;

			if (const auto folder_result = platform::create_folder(write_folder); folder_result.failed())
			{
				fatal = folder_result.format_error(str_format(tt.failed_to_create_folder_fmt.sv(), write_folder));
			}
			else
			{
				for (size_t index = 0; index < requests.size() && cancel_source->load() == cancel_version; ++index)
				{
					const auto& request = requests[index];
					const auto plan_index = request.plan_index;
					s.queue_ui([reached, plan_index, index] { reached(plan_index, index + 1); });
					file_encode_params params;
					params.jpeg_save_quality = jpeg_quality;
					params.webp_quality = webp_quality;
					params.webp_lossless = webp_lossless;
					params.jxl_quality = jxl_quality;
					params.jxl_lossless = jxl_lossless;
					params.avif_quality = avif_quality;
					params.avif_lossless = avif_lossless;
					// Converting asks for these settings, so a source already in the format
					// is encoded with them rather than copied as it was.
					params.reencode = true;

					// The review is a snapshot, and the write itself cannot refuse an existing
					// file. A destination that filled up in between belongs to something the user
					// never reviewed, so the row is left alone rather than written over - and so
					// is a reviewed one that has changed since, which is no longer the file the
					// user agreed to replace.
					const auto destination_exists = platform::exists(request.destination);

					if (destination_exists &&
					    (!request.replaces_existing ||
					     !unchanged_since_analysis(request.destination, request.destination_fi.modified,
					                               request.destination_fi.size)))
					{
						statuses[plan_index] = item_status::ignore;
						continue;
					}

					file_update_publish publish;
					publish.fail_if_exists = !request.replaces_existing;
					publish.require_unchanged_destination = request.replaces_existing;
					publish.destination_attributes = request.destination_fi;

					const auto result = ff.update(request.source, request.destination, {},
					                              request.max_side > 0 ? image_edits(request.max_side) : image_edits(),
					                              params, false, request.xmp, {}, {}, publish);

					// One unreadable or unwritable source must not decide the fate of the rest.
					// The row records the failure and the run carries on, so the result list
					// says exactly which items landed.
					if (result.success())
					{
						statuses[plan_index] = item_status::success;
						wrote_anything = true;
						change.paths.emplace_back(request.destination);
					}
					else
					{
						statuses[plan_index] = item_status::fail;
						if (first_error.empty()) first_error = result.format_error();
					}
				}
			}

			// Convert writes files nobody has told the index about; without this they
			// stay invisible until something else happens to rescan that folder.
			if (wrote_anything)
			{
				core::unique_folders written;
				written.emplace(write_folder);
				s.item_index.queue_validate_changed_folders(written);
			}
		}
		catch (const std::exception& e)
		{
			fatal = core::utf8_cast(e.what());
		}

		queue_run_results(s, finished, std::move(statuses), std::move(fatal), std::move(first_error),
		                  std::move(change));
	});
}

void batch_tool_view::run_metadata()
{
	const auto items = _state.selected_items().items();
	std::vector<update_request> requests;
	requests.reserve(items.size());
	for (const auto& item : items) requests.push_back({item->path(), item->xmp(), {}});
	run_updates(icon_index::edit_metadata, std::string(tt.command_edit_metadata.sv()), std::move(requests),
	            metadata_changes());
}

void batch_tool_view::run_dates()
{
	const auto items = _state.selected_items().items();
	std::vector<update_request> requests;
	requests.reserve(items.size());
	for (const auto& item : items)
		requests.push_back(
			{item->path(), item->xmp(), adjusted_item_date(item->media_created(), _new_start, _original_start)});
	run_updates(icon_index::time, std::string(tt.command_adjust_date.sv()), std::move(requests), {});
}

void batch_tool_view::run_updates(const icon_index icon, std::string title, std::vector<update_request> requests,
                                  metadata_edits edits)
{
	// See run_convert: a Close handled while the handles are released leaves this view.
	const auto generation_before_detach = processing_generation();
	const auto detach = std::make_shared<detach_file_handles>(_state);
	if (processing_generation() != generation_before_detach) return;
	begin_processing(requests.size());
	const auto generation = processing_generation();
	const auto cancel_source = processing_cancel_source();
	const auto cancel_version = cancel_source->load();
	_status = std::string(tt.processing.sv());
	auto finished = finish_run(generation, detach, title);
	_state.queue_async(async_queue::work,
	                   [&s = _state, reached = reach_run_row(generation), finished = std::move(finished), icon,
	                    title = std::move(title), requests = std::move(requests), edits = std::move(edits),
	                    cancel_source, cancel_version]() mutable
	{
		// Nothing has been attempted yet, so a row the run never reaches reports itself
		// as not run.
		std::vector<item_status> statuses(requests.size(), item_status::cancel);
		std::string fatal;
		std::string first_error;
		core::unique_folders written;
		try
		{
			files ff;
			metadata_edits dated;
			for (size_t index = 0; index < requests.size() && cancel_source->load() == cancel_version; ++index)
			{
				s.queue_ui([reached, index] { reached(index, index + 1); });
				const auto& request = requests[index];
				if (request.date_original)
				{
					dated = edits;
					dated.date_original = request.date_original;
				}

				// One file that cannot be written must not decide the fate of the rest.
				// The row records the failure and the run carries on - including when the
				// write throws, which a refused sidecar or a codec error does.
				try
				{
					const auto result = ff.update(request.path, request.date_original ? dated : edits, {},
					                              file_encode_params{}, false, request.xmp);
					statuses[index] = apply_batch_update_result(written, request.path.folder(), first_error, result);
				}
				catch (const std::exception& e)
				{
					statuses[index] = item_status::fail;
					if (first_error.empty()) first_error = core::utf8_cast(e.what());
				}
			}
		}
		catch (const std::exception& e)
		{
			fatal = core::utf8_cast(e.what());
		}

		// Outside the try: the write is invisible to the index until the folder is validated,
		// and a run that ended early still wrote everything it reported as written.
		if (!written.empty())
		{
			s.item_index.queue_validate_changed_folders(written);
		}

		session_change change{icon, title, {}};
		for (size_t index = 0; index < requests.size(); ++index)
			if (statuses[index] == item_status::success) change.paths.emplace_back(requests[index].path);

		queue_run_results(s, finished, std::move(statuses), std::move(fatal), std::move(first_error),
		                  std::move(change));
	});
}

view_controls_host& batch_tool_view::controls(ui::frame& owner)
{
	_panel = std::make_unique<view_controls_host>(_state, _host);
	auto* const result = _panel.get();
	auto& frame = owner;
	std::vector<view_element_ptr> controls;
	const auto& items = _state.selected_items();
	auto selection_thumbnails = std::make_unique<ui::selection_thumbnails_control>(frame);
	selection_thumbnails->selection_async(items.thumbs(), items.size(), _state._async);

	if (_mode == batch_tool_mode::convert)
	{
		controls.emplace_back(
			std::make_unique<view_info_element>(icon_index::convert, tt.command_convert, tt.convert_info));
		controls.emplace_back(std::move(selection_thumbnails));
		controls.emplace_back(std::make_unique<text_element>(format_plural_text(tt.convert_info_fmt, items)));
		controls.emplace_back(std::make_unique<divider_element>());
		controls.emplace_back(std::make_unique<text_element>(tt.destination_folder));
		controls.emplace_back(std::make_unique<ui::folder_picker_control>(frame, setting.write_folder, false,
		                                                                  [this](std::string_view) { refresh(); }));
		auto jpeg_options = std::make_unique<ui::group_control>();
		jpeg_options->add(std::make_unique<text_element>(tt.options_jpeg_quality));
		jpeg_options->add(std::make_unique<ui::slider_row>(std::string_view{}, setting.convert.jpeg_quality, 1, 100,
		                                                   [this] { refresh_encode_settings(); }));
		jpeg_options->add(std::make_unique<text_element>(tt.convert_jpeg_hdr));
		auto png_options = std::make_unique<ui::group_control>();
		png_options->add(std::make_unique<text_element>(tt.convert_gain_map_left_out));
		auto webp_options = std::make_unique<ui::group_control>();
		webp_options->add(std::make_unique<ui::slider_row>(std::string_view{}, setting.convert.webp_quality, 1, 100,
		                                                   [this] { refresh_encode_settings(); }));
		webp_options->add(std::make_unique<ui::check_control>(frame, tt.lossless_compression,
		                                                      setting.convert.webp_lossless, false, false,
		                                                      [this](bool) { refresh_encode_settings(); }));
		webp_options->add(std::make_unique<text_element>(tt.convert_webp_hdr));
		auto jxl_options = std::make_unique<ui::group_control>();
		jxl_options->add(std::make_unique<ui::slider_row>(std::string_view{}, setting.convert.jxl_quality, 1, 100,
		                                                  [this] { refresh_encode_settings(); }));
		jxl_options->add(std::make_unique<ui::check_control>(frame, tt.lossless_compression,
		                                                     setting.convert.jxl_lossless, false, false,
		                                                     [this](bool) { refresh_encode_settings(); }));
		jxl_options->add(std::make_unique<text_element>(tt.convert_gain_map_left_out));
		auto avif_options = std::make_unique<ui::group_control>();
		avif_options->add(std::make_unique<ui::slider_row>(std::string_view{}, setting.convert.avif_quality, 1, 100,
		                                                   [this] { refresh_encode_settings(); }));
		avif_options->add(std::make_unique<ui::check_control>(frame, tt.lossless_compression,
		                                                      setting.convert.avif_lossless, false, false,
		                                                      [this](bool) { refresh_encode_settings(); }));
		avif_options->add(std::make_unique<text_element>(tt.convert_keeps_hdr));
		struct format_choice
		{
			std::string_view label;
			bool* selected;
			ui::group_control* options;
			std::string_view extension;
		};
		const std::array<format_choice, 5> formats{{
			{tt.jpeg_best, &setting.convert.to_jpeg, jpeg_options.get(), ".jpg"},
			{tt.png_best, &setting.convert.to_png, png_options.get(), ".png"},
			{tt.webp_best, &setting.convert.to_webp, webp_options.get(), ".webp"},
			{tt.jxl_best, &setting.convert.to_jxl, jxl_options.get(), ".jxl"},
			{tt.avif_best, &setting.convert.to_avif, avif_options.get(), ".avif"},
		}};
		const auto extension = convert_extension();
		for (const auto& format : formats)
		{
			*format.selected = format.extension == extension;
			format.options->is_visible(*format.selected);
			controls.emplace_back(std::make_unique<ui::check_control>(frame, format.label, *format.selected, true,
			                                                          false,
			                                                          [this, formats, selected = format.selected,
			                                                           &panel = *result](const bool checked)
			{
				if (!checked) return;
				choose_convert_format(*selected);
				for (const auto& f : formats) f.options->is_visible(f.selected == selected);
				panel.scroll_controls();
				refresh();
			},
			                                                          radio_group_format));
		}
		controls.emplace_back(std::make_unique<divider_element>());
		auto dimension = std::make_unique<ui::check_control>(frame, tt.limit_output_dimensions,
		                                                     setting.convert.limit_dimension, false, false,
		                                                     [this](bool) { refresh_encode_settings(); });
		dimension->child(std::make_unique<ui::num_control>(frame, std::string_view{}, setting.convert.max_side, false,
		                                                   [this](int) { refresh_encode_settings(); }));
		controls.emplace_back(std::move(dimension));
		controls.emplace_back(std::make_unique<divider_element>());
		controls.emplace_back(create_collision_policy_control(frame, setting.convert.collision, [this] { refresh(); }));
		controls.emplace_back(std::make_unique<divider_element>());
		controls.emplace_back(std::move(jpeg_options));
		controls.emplace_back(std::move(png_options));
		controls.emplace_back(std::move(webp_options));
		controls.emplace_back(std::move(jxl_options));
		controls.emplace_back(std::move(avif_options));
	}
	else if (_mode == batch_tool_mode::metadata)
	{
		// The fields are filled before the controls showing them are made, as the panel is made before the view opens.
		seed_metadata_fields();
		controls.emplace_back(std::make_unique<view_info_element>(icon_index::edit_metadata, tt.command_edit_metadata,
		                                                          tt.edit_metadata_info));
		controls.emplace_back(std::move(selection_thumbnails));
		controls.emplace_back(std::make_unique<text_element>(format_plural_text(tt.edit_metadata_fmt, items)));
		controls.emplace_back(std::make_unique<divider_element>());
		controls.emplace_back(std::make_unique<text_element>(tt.metadata_select_field));
		// docs/design.md#metadata-editing-and-files: every field shows what the selection holds, and is in the run -
		// its box ticked - while it holds something else. A box ticked or cleared by hand puts a field in the run as it
		// is, or leaves it out.
		auto make_check = [&](const text_t& label, bool& selected)
		{
			auto check = std::make_unique<ui::check_control>(frame, label, selected, false, false,
			                                                 [this](bool) { refresh(); });
			check->keep_child_enabled();
			return check;
		};
		// What a field's control calls as it changes: the box follows whether the field still holds what it opened
		// with. The control is the box's child, so it never outlives the box.
		const auto follow = [this](ui::check_control& box, std::function<bool()> changed_since_opening)
		{
			return [this, box = &box, changed = std::move(changed_since_opening)]
			{
				box->checked(changed());
				refresh();
			};
		};
		// A field the selected items disagree on opens empty, saying so.
		const auto cue_of = [this](const void* const value)
		{
			return std::ranges::find(_metadata_mixed, value) != _metadata_mixed.end()
			           ? std::string(tt.metadata_items_differ.sv())
			           : std::string{};
		};
		const auto& opened = _metadata_seed;
		// A text field, and what puts the keyboard in it.
		auto add_field = [&](const text_t& label, bool& selected, std::string& value, const std::string& opened_with,
		                     const bool multiline = false) -> std::function<void()>
		{
			auto check = make_check(label, selected);
			auto changed = follow(*check,
			                      [value = &value, opened_with = &opened_with] { return *value != *opened_with; });
			auto typed = [changed = std::move(changed)](std::string_view)
			{
				changed();
			};
			std::function<void()> focus;

			if (multiline)
			{
				auto edit = std::make_unique<ui::multi_line_edit_control>(frame, value, 3, true, std::move(typed), true,
				                                                          nullptr, cue_of(&value));
				focus = [edit = edit.get()]
				{
					edit->focus();
				};
				check->child(std::move(edit));
			}
			else
			{
				auto edit = std::make_unique<ui::edit_control>(frame, std::string_view{}, value, std::move(typed),
				                                               nullptr, cue_of(&value));
				focus = [edit = edit.get()]
				{
					edit->focus();
				};
				check->child(std::move(edit));
			}

			controls.emplace_back(std::move(check));
			return focus;
		};
		// Any other field: its control, made given what to call as it changes.
		auto add_control_field = [&](const text_t& label, bool& selected, std::function<bool()> changed_since_opening,
		                             const std::function<view_element_ptr(std::function<void()>)>& make)
		{
			auto check = make_check(label, selected);
			check->child(make(follow(*check, std::move(changed_since_opening))));
			controls.emplace_back(std::move(check));
		};
		add_field(tt.prop_name_title, setting.set_title, _metadata_title, opened.title);
		add_field(tt.prop_name_comment, setting.set_comment, _metadata_comment, opened.comment, true);
		add_field(tt.prop_name_synopsis, setting.set_synopsis, _metadata_synopsis, opened.synopsis, true);
		add_field(tt.prop_name_artist, setting.set_artist, setting.artist, opened.artist);
		auto focus_description = add_field(tt.prop_name_description, setting.set_caption, setting.caption,
		                                   opened.caption, true);
		add_field(tt.prop_name_album, setting.set_album, setting.album, opened.album);
		add_field(tt.album_artist, setting.set_album_artist, setting.album_artist, opened.album_artist);
		add_control_field(tt.prop_name_genre, setting.set_genre, [this]
		{ return setting.genre != _metadata_seed.genre; }, [&](std::function<void()> changed) -> view_element_ptr
		{
			auto genre_group = std::make_unique<ui::group_control>();
			genre_group->add(std::make_unique<ui::edit_picker_control>(frame, setting.genre,
			                                                           genre_suggestions(_state, items),
			                                                           [changed = std::move(changed)](std::string_view)
			{ changed(); }, cue_of(&setting.genre)));
			genre_group->add(std::make_unique<text_element>(tt.genre_separator_help));
			return genre_group;
		});
		add_field(tt.prop_name_show, setting.set_tv_show, setting.tv_show, opened.show);
		add_control_field(tt.prop_name_rating, setting.set_rating, [this]
		{ return _metadata_rating != _metadata_seed.rating; }, [this](std::function<void()> changed) -> view_element_ptr
		{
			return std::make_unique<rating_edit_control>(_metadata_rating,
			                                             [changed = std::move(changed)](int) { changed(); });
		});
		add_control_field(tt.prop_name_year, setting.set_year, [this] { return _metadata_year != _metadata_seed.year; },
		                  [&](std::function<void()> changed) -> view_element_ptr
		{
			return std::make_unique<ui::num_control>(frame, std::string_view{}, _metadata_year, true,
			                                         [changed = std::move(changed)](int) { changed(); });
		});
		// A date field carries what the item holds now, inside the checkbox: the value a run is about
		// to replace is worth seeing beside its replacement.
		auto add_date_field = [&](const text_t& label, bool& selected, core::date_t& value,
		                          const core::date_t& opened_with, const prop::date_concept kind)
		{
			add_control_field(label, selected, [value = &value, opened_with = &opened_with]
			{ return !(*value == *opened_with); }, [&](std::function<void()> changed) -> view_element_ptr
			{
				auto group = std::make_unique<ui::group_control>();
				group->add(std::make_unique<ui::date_control>(frame, value, true, std::move(changed)));

				if (const auto current = agreed_date(items, label.sv(), kind))
				{
					auto table = std::make_unique<ui::table_element>();
					table->add(current->label, current->value, current->source);
					group->add(std::move(table));
				}

				return group;
			});
		};
		add_date_field(tt_prep(tt.prop_name_original.sv()), setting.set_original, _metadata_date_original,
		               opened.date_original, prop::date_concept::original);
		add_date_field(tt_prep(tt.prop_name_created.sv()), setting.set_created, _metadata_date_created,
		               opened.date_created, prop::date_concept::created);
		// Modified is a fact about the file rather than a field, so the editor reports it and does not
		// offer it. Named only where the whole selection agrees, for the reason above.
		if (const auto modified = agreed_date(items, tt_prep(tt.prop_name_modified.sv()), prop::date_concept::modified))
		{
			auto table = std::make_unique<ui::table_element>();
			table->add(modified->label, modified->value, modified->source);
			controls.emplace_back(std::move(table));
		}
		const auto add_pair_field =
			[&](const text_t& label, bool& selected, core::xy8& value, const core::xy8& opened_with)
		{
			add_control_field(label, selected, [value = &value, opened_with = &opened_with]
			{ return !(*value == *opened_with); }, [&](std::function<void()> changed) -> view_element_ptr
			{ return std::make_unique<ui::num_pair_control>(frame, std::string_view{}, value, std::move(changed)); });
		};
		add_pair_field(tt.prop_name_episode, setting.set_episode, _metadata_episode, opened.episode);
		add_control_field(tt.prop_name_season, setting.set_season, [this]
		{ return _metadata_season != _metadata_seed.season; }, [&](std::function<void()> changed) -> view_element_ptr
		{
			return std::make_unique<ui::num_control>(frame, std::string_view{}, _metadata_season, true,
			                                         [changed = std::move(changed)](int) { changed(); });
		});
		add_pair_field(tt.prop_name_track, setting.set_track, _metadata_track, opened.track);
		add_pair_field(tt.prop_name_disk, setting.set_disk, _metadata_disk, opened.disk);
		add_field(tt.copyright_notice, setting.set_copyright_notice, setting.copyright_notice, opened.copyright_notice,
		          true);
		add_field(tt.copyright_creator, setting.set_copyright_creator, setting.copyright_creator,
		          opened.copyright_creator);
		add_field(tt.copyright_source, setting.set_copyright_source, setting.copyright_source, opened.copyright_source);
		add_field(tt.copyright_credit, setting.set_copyright_credit, setting.copyright_credit, opened.copyright_credit);
		add_field(tt.copyright_url, setting.set_copyright_url, setting.copyright_url, opened.copyright_url);
		// Edit description opens with the keyboard in Description, once: the panel made as the editor opens can be made
		// again before it is first laid out, so the request lasts until a panel has taken it.
		if (_focus_description)
		{
			result->initial_focus = [this, focus = std::move(focus_description)]
			{
				_focus_description = false;
				focus();
			};
		}
	}
	else
	{
		// The controls are built before the view is activated, so the starting date must be known here
		// or the picker would show a date that neither the preview nor the run would use.
		update_date_start();
		controls.emplace_back(
			std::make_unique<view_info_element>(icon_index::time, tt.command_adjust_date, tt.adjust_date_info));
		controls.emplace_back(std::move(selection_thumbnails));
		controls.emplace_back(std::make_unique<text_element>(format_plural_text(tt.adjust_date_info_fmt, items)));
		controls.emplace_back(std::make_unique<divider_element>());
		controls.emplace_back(std::make_unique<text_element>(tt.adjust_date_help1));
		controls.emplace_back(std::make_unique<text_element>(tt.adjust_date_help2));
		controls.emplace_back(std::make_unique<text_element>(tt.adjust_date_help3));
		controls.emplace_back(std::make_unique<divider_element>());
		controls.emplace_back(std::make_unique<text_element>(tt.starting_date_label));
		controls.emplace_back(std::make_unique<ui::date_control>(frame, _new_start, true, [this] { refresh(); }));
	}

	for (const auto& control : controls)
	{
		control->margin.cx = 8;
		control->margin.cy = 4;
	}
	result->_controls = std::move(controls);
	return *result;
}
