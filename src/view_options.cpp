// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The Options view: every setting the user can change, on one page that fills the window, in the
// sections a user looks for - the collection first, then viewing and playback, the sidebar, editing and
// saving, and general settings - each under its own shaded header, with its cards in as many columns as fit.
// It edits a copy of the settings; Save options and close commits only what the page edits, and asks for the
// work a change needs - a re-index, a language, an audio device - while Cancel discards the copy, and Close,
// Escape and closing Diffractor ask before they discard a change.

#include "pch.h"
#include "view_options.h"
#include "app_commands.h"
#include "app_dialogs.h"
#include "app_text.h"
#include "view_faces.h"

namespace
{
	constexpr auto options_docs_url = "https://www.diffractor.com/docs";

	// Each set of radio buttons on the page needs its own group; see ui::radio_group_default.
	constexpr int radio_group_subtitles = 20;
	constexpr int radio_group_repeat = 21;
	constexpr int radio_group_navigator = 22;

	constexpr prop::library_kind all_library_kinds[] = {prop::library_kind::automatic, prop::library_kind::personal,
	                                                    prop::library_kind::films_tv, prop::library_kind::music};

	// Offered for subtitles beyond the app's own languages: the languages films are most often subtitled in.
	// clang-format off
	constexpr std::string_view subtitle_languages[] = {
		"en", "ar", "cs", "da", "de", "el", "es", "fi", "fr", "he", "hi", "hu", "it", "ja", "ko", "nl", "no", "pl",
		"pt", "ro", "ru", "sv", "tr", "uk", "zh"
	};
	// clang-format on

	std::string_view library_kind_name(const prop::library_kind kind)
	{
		switch (kind)
		{
		case prop::library_kind::personal: return tt.library_kind_personal;
		case prop::library_kind::films_tv: return tt.library_kind_films_tv;
		case prop::library_kind::music: return tt.library_kind_music;
		case prop::library_kind::automatic: break;
		}

		return tt.library_kind_automatic;
	}

	std::string subtitle_language_name(const std::string_view code)
	{
		return code.empty() ? std::string(tt.subtitle_language_app.sv()) : language_name(code);
	}

	std::string sound_device_name(const std::string_view id, const std::vector<platform::sound_device>& devices)
	{
		const auto found = std::ranges::find(devices, id, &platform::sound_device::id);
		return found != devices.end() ? found->name : std::string(tt.audio_device_default.sv());
	}

	// What the screen chooser shows: Automatic, or the screen chosen, by the name the page gave it then.
	std::string other_screen_text(const settings_t& s)
	{
		if (s.other_screen.empty()) return std::string(tt.screen_automatic.sv());
		return s.other_screen_name.empty() ? s.other_screen : s.other_screen_name;
	}

	// The app's languages: English, and each translation installed beside it.
	std::vector<std::string> installed_languages()
	{
		std::vector<std::string> result = {"en"};
		const auto folder = platform::known_path(platform::known_folder::running_app_folder).combine("languages");

		for (const auto& f : platform::iterate_file_items(folder, false).files)
		{
			const auto path = folder.combine_file(f.name);
			if (core::icmp(path.extension(), ".po") == 0) result.emplace_back(path.file_name_without_extension());
		}

		std::ranges::sort(result.begin() + 1, result.end());
		return result;
	}

	// Sections in as many columns as the width allows, each placed in the column that is shortest so far, so
	// sections of very different heights pack without leaving gaps.
	class options_columns final : public view_elements
	{
	public:
		sizei measure(render::measure_context& mc, const int width_limit) const override
		{
			return {width_limit, arrange(mc, recti(0, 0, width_limit, 0), false)};
		}

		void layout(render::measure_context& mc, const recti bounds_in) override
		{
			update_style_from_children();
			bounds = bounds_in;
			arrange(mc, bounds_in, true);
		}

	private:
		int arrange(render::measure_context& mc, const recti area, const bool place) const
		{
			const auto gap = mc.padding2 * 4;
			const auto min_width = core::round(340 * mc.scale_factor);
			const auto columns = std::clamp((area.width() + gap) / (min_width + gap), 1, 4);
			const auto width = (area.width() - gap * (columns - 1)) / columns;
			std::vector<int> heights(columns, 0);

			for (const auto& c : _children)
			{
				if (!c->is_visible()) continue;

				const auto column = static_cast<int>(std::ranges::min_element(heights) - heights.begin());
				const auto child_margin = c->margin * mc.scale_factor;
				const auto extent = c->measure(mc, width - child_margin.cx * 2);
				const auto left = area.left + column * (width + gap);
				const auto top = area.top + heights[column];

				if (place)
				{
					c->layout(mc, recti(left + child_margin.cx, top + child_margin.cy, left + width - child_margin.cx,
					                    top + child_margin.cy + extent.cy));
				}

				heights[column] += extent.cy + child_margin.cy * 2 + gap;
			}

			const auto tallest = std::ranges::max(heights);
			return tallest > 0 ? tallest - gap : 0;
		}
	};

	std::unique_ptr<ui::group_control> make_section(const std::string_view title)
	{
		auto result = std::make_unique<ui::group_control>();
		result->add(std::make_unique<ui::title_control>(title));
		return result;
	}

	// A choice of one value from a menu, with what is chosen beside the button that opens it.
	std::unique_ptr<ui::select_control> make_chooser(
		ui::frame& frame, std::string& text, std::function<std::vector<ui::command_ptr>(ui::select_control*)> commands)
	{
		return std::make_unique<ui::select_control>(frame, std::string_view{}, text, std::move(commands),
		                                            icon_index::down);
	}

	// The collection as the page's copy names it now, its other folders as typed.
	settings_t::index_t edited_collection(const options_view::edit_state& edit)
	{
		auto result = edit.settings.collection;
		result.more_folders = core::combine(split_collection_folders(edit.more_folders), "\n", true);
		return result;
	}

	const options_view::edit_state::folder_choice* find_choice(const options_view::edit_state& edit,
	                                                           const core::folder_path folder)
	{
		const auto found = std::ranges::find_if(edit.folders, [folder](const auto& c) { return c->folder == folder; });
		return found != edit.folders.end() ? found->get() : nullptr;
	}

	// What the page says of a folder, made when the folder is first listed: its subfolders taken, and its names
	// deciding what it holds.
	std::shared_ptr<options_view::edit_state::folder_choice> choice_for(options_view::edit_state& edit,
	                                                                    const core::folder_path folder)
	{
		const auto found = std::ranges::find_if(edit.folders, [folder](const auto& c) { return c->folder == folder; });
		if (found != edit.folders.end()) return *found;

		auto result = std::make_shared<options_view::edit_state::folder_choice>();
		result->folder = folder;
		result->kind_name = library_kind_name(result->kind);
		edit.folders.emplace_back(result);
		return result;
	}

	// The folders the page's copy names, each with whether the collection takes its subfolders and what it holds.
	// It follows the folders ticked and typed above as they change, so a folder is set before it is first read.
	class collection_folder_list final : public view_elements
	{
		std::shared_ptr<options_view::edit_state> _edit;
		// The frame the page is drawn in, by id, which the controls are made for and laid out in again.
		ui::frame_id _parent = 0;
		std::vector<core::folder_path> _listed;
		std::vector<core::folder_path> _roots;
		bool _built = false;

		ui::frame& parent() const
		{
			auto* const f = ui::find_frame(_parent);
			return f ? *f : ui::no_frame();
		}

		void build()
		{
			clear();

			if (_listed.empty())
			{
				add(std::make_unique<text_element>(tt.options_library_types_choose));
				return;
			}

			for (const auto& folder : _listed)
			{
				const auto choice = choice_for(*_edit, folder);

				if (std::ranges::find(_roots, folder) != _roots.end())
				{
					// Named for its folder, so each box can be told apart - read aloud, or set by an agent session.
					add(std::make_unique<ui::check_control>(parent(),
					                                        str_format(tt.options_include_subfolders.sv(),
					                                                   folder.text()),
					                                        choice->subfolders));
				}
				else
				{
					add(std::make_unique<text_element>(folder.text()));
				}

				add(make_chooser(parent(), choice->kind_name, [choice](ui::select_control* const sel)
				{
					std::vector<ui::command_ptr> result;

					for (const auto kind : all_library_kinds)
					{
						auto c = std::make_shared<ui::command>();
						c->text = library_kind_name(kind);
						c->checked = choice->kind == kind;
						c->invoke = [choice, sel, kind]
						{
							choice->kind = kind;
							choice->kind_name = library_kind_name(kind);
							sel->update_text(choice->kind_name);
						};
						result.emplace_back(std::move(c));
					}

					return result;
				}));
			}
		}

	public:
		collection_folder_list(std::shared_ptr<options_view::edit_state> edit, const ui::frame& frame) :
			_edit(std::move(edit)), _parent(frame.id())
		{
			flex_container.direction = ui::flex_direction::column;
			flex_container.wrap = ui::flex_wrap::no_wrap;
			flex_container.align_items = ui::flex_align::start;
			padding(0);
			refresh(false);
		}

		// Lists the folders the page's copy names now, and lays the page out again where that changed the list.
		void refresh(const bool lay_out = true)
		{
			const auto collection = edited_collection(*_edit);
			auto listed = library_type_folders(collection, _edit->local);
			auto roots = collection_root_folders(collection, _edit->local);
			if (_built && listed == _listed && roots == _roots) return;

			_listed = std::move(listed);
			_roots = std::move(roots);
			_built = true;
			build();

			if (lay_out) parent().layout();
		}
	};
}

std::vector<core::folder_path> collection_root_folders(const settings_t::index_t& collection,
                                                       const platform::local_folders_result& local)
{
	std::vector<core::folder_path> result;

	const auto add = [&result](const core::folder_path folder)
	{
		if (folder.is_empty()) return;
		if (std::ranges::any_of(result, [folder](const core::folder_path f) { return f == folder; })) return;
		result.emplace_back(folder);
	};

	if (collection.pictures) add(local.pictures);
	if (collection.video) add(local.video);
	if (collection.music) add(local.music);
	if (collection.drop_box) add(local.dropbox_photos);
	if (collection.onedrive_pictures) add(local.onedrive_pictures);
	if (collection.onedrive_video) add(local.onedrive_video);
	if (collection.onedrive_music) add(local.onedrive_music);

	for (const auto line : split_collection_folders(collection.more_folders))
	{
		const auto folder = core::trim(line);
		if (!folder.empty() && !core::is_exclude(folder) && core::is_path(folder)) add(core::folder_path(folder));
	}

	return result;
}

std::vector<core::folder_path> library_type_folders(const settings_t::index_t& collection,
                                                    const platform::local_folders_result& local)
{
	auto result = collection_root_folders(collection, local);

	for (const auto& [folder, kind] : parse_library_types(collection.library_types))
	{
		if (std::ranges::none_of(result, [folder](const core::folder_path f) { return f == folder; }))
			result.emplace_back(folder);
	}

	return result;
}

std::vector<screen_choice> screen_choices(const std::span<const platform::monitor> all)
{
	std::vector<const platform::monitor*> by_place;
	by_place.reserve(all.size());
	for (const auto& m : all) by_place.push_back(&m);
	std::ranges::stable_sort(by_place, {},
	                         [](const platform::monitor* m) { return std::pair(m->bounds.left, m->bounds.top); });

	std::vector<std::string> names;
	names.reserve(by_place.size());
	for (const auto* const m : by_place)
		names.emplace_back(m->name.empty() ? prop::format_dimensions(m->bounds.extent()) : m->name);

	std::vector<screen_choice> result;
	result.reserve(by_place.size());
	for (size_t i = 0; i < by_place.size(); ++i)
	{
		const auto same = std::ranges::count(names, names[i]);
		const auto number = std::count(names.begin(), names.begin() + static_cast<ptrdiff_t>(i) + 1, names[i]);
		result.push_back({by_place[i]->id, same > 1 ? std::format("{} ({})", names[i], number) : names[i]});
	}

	return result;
}

// Every setting the page edits, in pairs: a field of `from` and the same field of `to`. Saving copies each pair
// and asking whether anything changed compares each, so neither can miss a setting the other has.
template <typename To, typename Visit> static void visit_edited_options(const settings_t& from, To& to, Visit&& visit)
{
	// Viewing
	visit(from.show_rotated, to.show_rotated);
	visit(from.scale_up, to.scale_up);
	visit(from.highlight_large_items, to.highlight_large_items);
	visit(from.sort_dates_descending, to.sort_dates_descending);
	visit(from.sort_names_descending, to.sort_names_descending);
	visit(from.sort_sizes_ascending, to.sort_sizes_ascending);
	visit(from.large_font, to.large_font);
	visit(from.show_shadow, to.show_shadow);
	visit(from.raw_preview, to.raw_preview);
	visit(from.verbose_metadata, to.verbose_metadata);
	visit(from.zoom_navigator, to.zoom_navigator);
	visit(from.stop_at_ends, to.stop_at_ends);
	visit(from.on_this_day_folders, to.on_this_day_folders);
	visit(from.on_this_day_people, to.on_this_day_people);

	// Application
	visit(from.show_hidden, to.show_hidden);
	visit(from.reuse_existing_window, to.reuse_existing_window);
	visit(from.confirm_deletions, to.confirm_deletions);
	visit(from.confirm_rotations, to.confirm_rotations);
	visit(from.show_help_tooltips, to.show_help_tooltips);
	visit(from.language, to.language);

	// Playback
	visit(from.auto_play, to.auto_play);
	visit(from.auto_advance, to.auto_advance);
	visit(from.last_played_pos, to.last_played_pos);
	visit(from.repeat, to.repeat);
	visit(from.sound_device, to.sound_device);
	visit(from.slideshow_delay, to.slideshow_delay);
	visit(from.seek_step, to.seek_step);
	visit(from.subtitles, to.subtitles);
	visit(from.subtitle_language, to.subtitle_language);

	// Another screen
	visit(from.other_screen, to.other_screen);
	visit(from.other_screen_name, to.other_screen_name);
	visit(from.other_screen_captions, to.other_screen_captions);

	// Collection
	visit(from.collection, to.collection);
	visit(from.read_nfo, to.read_nfo);

	// Sidebar
	visit(from.show_sidebar, to.show_sidebar);
	visit(from.sidebar.show_total_items, to.sidebar.show_total_items);
	visit(from.sidebar.show_history, to.sidebar.show_history);
	visit(from.sidebar.show_world_map, to.sidebar.show_world_map);
	visit(from.sidebar.show_drives, to.sidebar.show_drives);
	visit(from.sidebar.show_favorite_searches, to.sidebar.show_favorite_searches);
	visit(from.sidebar.show_tags, to.sidebar.show_tags);
	visit(from.sidebar.show_ratings, to.sidebar.show_ratings);
	visit(from.sidebar.show_labels, to.sidebar.show_labels);
	visit(from.sidebar.show_favorite_tags_only, to.sidebar.show_favorite_tags_only);
	visit(from.sidebar.history_start_year, to.sidebar.history_start_year);
	visit(from.favorite_searches, to.favorite_searches);
	visit(from.favorite_tags, to.favorite_tags);

	// Saving
	visit(from.create_originals, to.create_originals);
	visit(from.jpeg_save_quality, to.jpeg_save_quality);
	visit(from.webp_quality, to.webp_quality);
	visit(from.webp_lossless, to.webp_lossless);
	visit(from.jxl_quality, to.jxl_quality);
	visit(from.jxl_lossless, to.jxl_lossless);
	visit(from.avif_quality, to.avif_quality);
	visit(from.avif_lossless, to.avif_lossless);

	// Updates and advanced
#ifndef DIFFRACTOR_PACKAGE_UPDATES
	visit(from.check_for_updates, to.check_for_updates);
#endif
#ifndef WINSTORE
	visit(from.send_crash_dumps, to.send_crash_dumps);
#endif
	visit(from.use_gpu, to.use_gpu);
	visit(from.use_d3d11va, to.use_d3d11va);
	visit(from.show_debug_info, to.show_debug_info);
}

void apply_edited_options(const settings_t& from, settings_t& to)
{
	visit_edited_options(from, to, [](const auto& field_from, auto& field_to) { field_to = field_from; });
	to.slideshow_delay = std::clamp(to.slideshow_delay, settings_t::min_slideshow_delay,
	                                settings_t::max_slideshow_delay);
	to.seek_step = std::clamp(to.seek_step, settings_t::min_seek_step, settings_t::max_seek_step);
}

bool edited_options_differ(const settings_t& a, const settings_t& b)
{
	auto differ = false;
	visit_edited_options(a, b, [&differ](const auto& field_a, const auto& field_b)
	{ differ = differ || !(field_a == field_b); });
	return differ;
}

// A list the page edits a line each - what On this day leaves out - as the settings store it: a line each, trimmed,
// with no empty ones, so a blank line typed and taken away again is no change.
static std::string stored_lines(const std::string_view text)
{
	std::string result;

	for (const auto line : split_collection_folders(text))
	{
		const auto entry = core::trim(line);
		if (entry.empty()) continue;
		if (!result.empty()) result += '\n';
		result += entry;
	}

	return result;
}

// The page's copy as Save stores it: its text forms put back into what is stored.
static settings_t stored_form(const options_view::edit_state& edit)
{
	auto result = edit.settings;
	result.collection = edited_collection(edit);

	// What the page says of each folder it lists now. Only a collection folder can be taken without its subfolders:
	// one no longer in the collection keeps no such choice, to come back with it unseen.
	std::vector<std::pair<core::folder_path, prop::library_kind>> kinds;
	std::vector<core::folder_path> without_subfolders;
	const auto roots = collection_root_folders(result.collection, edit.local);

	for (const auto& folder : library_type_folders(result.collection, edit.local))
	{
		const auto* const choice = find_choice(edit, folder);
		if (!choice) continue;
		kinds.emplace_back(folder, choice->kind);
		const auto is_root = std::ranges::find(roots, folder) != roots.end();
		if (is_root && !choice->subfolders) without_subfolders.emplace_back(folder);
	}

	result.collection.library_types = format_library_types(kinds);
	result.collection.without_subfolders = format_folders_without_subfolders(without_subfolders);
	result.subtitles = edit.subtitles_off      ? subtitle_mode::off
	                   : edit.subtitles_always ? subtitle_mode::always
	                                           : subtitle_mode::foreign;
	result.repeat = edit.repeat_one   ? repeat_mode::repeat_one
	                : edit.repeat_all ? repeat_mode::repeat_all
	                                  : repeat_mode::repeat_none;
	result.zoom_navigator = edit.navigator_off ? zoom_navigator_mode::off : zoom_navigator_mode::auto_hide;
	result.on_this_day_folders = stored_lines(edit.on_this_day_folders);
	result.on_this_day_people = stored_lines(edit.on_this_day_people);
	result.favorite_searches = parse_favorite_searches(edit.favorite_searches);
	return result;
}

void options_view::open(const options_section section)
{
	// Its commands are disabled while the page shows, and a key pressed before that lands must not swap the copy
	// its controls edit for one that Save would commit unedited.
	if (_state.view_mode() == view_type::options) return;

	auto edit = std::make_shared<edit_state>();
	edit->settings = setting;

	const auto& s = edit->settings;
	edit->more_folders = core::combine(split_collection_folders(s.collection.more_folders), "\r\n", false);
	edit->local = platform::local_folders();

	const auto kinds = parse_library_types(s.collection.library_types);
	const auto without_subfolders = parse_folders_without_subfolders(s.collection.without_subfolders);

	for (const auto& folder : library_type_folders(s.collection, edit->local))
	{
		const auto found = std::ranges::find(kinds, folder, &std::pair<core::folder_path, prop::library_kind>::first);
		const auto choice = choice_for(*edit, folder);
		choice->subfolders = !without_subfolders.contains(folder);
		choice->kind = found != kinds.end() ? found->second : prop::library_kind::automatic;
		choice->kind_name = library_kind_name(choice->kind);
	}

	edit->language_name = language_name(s.language);
	edit->subtitle_language_name = subtitle_language_name(s.subtitle_language);
	edit->sound_device_name = sound_device_name(s.sound_device, platform::list_audio_playback_devices());
	edit->screen_name = other_screen_text(s);
	edit->subtitles_off = s.subtitles == subtitle_mode::off;
	edit->subtitles_always = s.subtitles == subtitle_mode::always;
	edit->subtitles_foreign = s.subtitles == subtitle_mode::foreign;
	edit->repeat_none = s.repeat == repeat_mode::repeat_none;
	edit->repeat_one = s.repeat == repeat_mode::repeat_one;
	edit->repeat_all = s.repeat == repeat_mode::repeat_all;
	edit->navigator_auto_hide = s.zoom_navigator != zoom_navigator_mode::off;
	edit->navigator_off = s.zoom_navigator == zoom_navigator_mode::off;
	edit->on_this_day_folders = core::combine(split_collection_folders(s.on_this_day_folders), "\r\n", false);
	edit->on_this_day_people = core::combine(split_collection_folders(s.on_this_day_people), "\r\n", false);
	edit->favorite_searches = format_favorite_searches(s.favorite_searches);

	_opened = std::make_shared<const settings_t>(stored_form(*edit));
	_edit = std::move(edit);
	_section = section;
	if (_actions.pause_media) _media_pause = _actions.pause_media();
	_state.view_mode(view_type::options);
}

void options_view::close()
{
	_state.view_mode(view_type::items);
}

void options_view::cancel()
{
	close();
}

bool options_view::has_changes() const
{
	return _edit && _opened &&
	       (edited_options_differ(stored_form(*_edit), *_opened) ||
	        _edit->settings.faces.photos != _opened->faces.photos ||
	        _edit->settings.faces.videos != _opened->faces.videos);
}

bool options_view::leave()
{
	const auto choice = has_changes() && _actions.ask_to_save ? _actions.ask_to_save() : options_leave_choice::discard;

	if (choice == options_leave_choice::stay) return false;
	if (choice == options_leave_choice::save) save();
	else close();
	return true;
}

options_leave_choice ask_to_save_options(ui::frame& parent)
{
	auto answer = options_leave_choice::stay;
	const auto dlg = make_dlg(parent);
	auto& frame = dlg->frame();

	if (dlg->show_modal(
			{
				set_margin(std::make_unique<ui::title_control2>(frame, icon_index::settings, tt.options_title,
	                                                            tt.options_unsaved_prompt)),
				std::make_unique<divider_element>(),
				ui::save_discard_cancel(
					[&answer, &frame]
	{
		answer = options_leave_choice::save;
		frame.close(false);
	},
					[&answer, &frame]
	{
		answer = options_leave_choice::discard;
		frame.close(false);
	}, [&frame] { frame.close(true); }),
			},
			{44}, {44}) != ui::close_result::ok)
		return options_leave_choice::stay;
	return answer;
}

void options_view::help()
{
	platform::open(options_docs_url);
}

void options_view::save()
{
	if (!_edit)
	{
		cancel();
		return;
	}

	const auto edited = stored_form(*_edit);

	const auto collection_changed = edited.collection.pictures != setting.collection.pictures ||
	                                edited.collection.video != setting.collection.video ||
	                                edited.collection.music != setting.collection.music ||
	                                edited.collection.drop_box != setting.collection.drop_box ||
	                                edited.collection.onedrive_pictures != setting.collection.onedrive_pictures ||
	                                edited.collection.onedrive_video != setting.collection.onedrive_video ||
	                                edited.collection.onedrive_music != setting.collection.onedrive_music ||
	                                edited.collection.more_folders != setting.collection.more_folders ||
	                                edited.collection.library_types != setting.collection.library_types ||
	                                edited.collection.without_subfolders != setting.collection.without_subfolders;
	const auto language_changed = edited.language != setting.language;
	const auto sound_device_changed = edited.sound_device != setting.sound_device;
	const auto read_nfo_changed = edited.read_nfo != setting.read_nfo;
	const auto faces_changed = edited.faces.photos != setting.faces.photos ||
	                           edited.faces.videos != setting.faces.videos;
	const auto on_this_day_changed = edited.on_this_day_folders != setting.on_this_day_folders ||
	                                 edited.on_this_day_people != setting.on_this_day_people;

	apply_edited_options(edited, setting);

	if (sound_device_changed) _state.change_audio_device(setting.sound_device);

	// What On this day leaves out reaches the searches it makes, and the years its link counted are for another
	// question now. Saving lists the items again, so a related search open now leaves them out too.
	if (on_this_day_changed)
	{
		df::set_on_this_day_exclusions(on_this_day_exclusions_of(setting));
		_state.forget_on_this_day();
	}

	// Only a change re-walks the collection, as it always has. An .nfo is read as a video is scanned, so a
	// change to whether they are read has the collection read again.
	auto invalid = view_invalid::options | view_invalid::media_elements;
	if (collection_changed) invalid = invalid | view_invalid::index;
	if (read_nfo_changed) invalid = invalid | view_invalid::index_rebuild;
	_state.invalidate_view(invalid);

	close();

	// Face search is turned on as the Faces view turns it on, saying first what it will read.
	if (faces_changed) turn_on_face_search(_state, _host.owner(), edited.faces.photos, edited.faces.videos);

	if (language_changed && _actions.select_language) _actions.select_language(setting.language);
}

std::string_view options_view::title()
{
	_title = std::format("{}: {}", core::app_name(), tt.options_title.sv());
	return _title;
}

view_bars options_view::bars() const
{
	return task_view_bars({commands::options_help, commands::options_cancel, commands::options_save});
}

view_controls_host& options_view::controls(ui::frame& owner)
{
	_panel = std::make_unique<view_controls_host>(_state, _host);
	auto* const result = _panel.get();
	auto& frame = owner;

	if (!_edit) return *result;

	const auto edit = _edit;
	auto& s = edit->settings;
	const auto local = platform::local_folders();

	// Viewing
	auto viewing = make_section(tt.options_viewing_title);
	viewing->add(std::make_unique<ui::check_control>(frame, tt.options_show_rotated, s.show_rotated));
	viewing->add(std::make_unique<ui::check_control>(frame, tt.command_scale_up, s.scale_up));
	viewing->add(std::make_unique<ui::check_control>(frame, tt.command_highlight_large_items, s.highlight_large_items));
	viewing->add(std::make_unique<ui::check_control>(frame, tt.command_sort_dates_descending, s.sort_dates_descending));
	viewing->add(std::make_unique<ui::check_control>(frame, tt.command_sort_names_descending, s.sort_names_descending));
	viewing->add(std::make_unique<ui::check_control>(frame, tt.command_sort_sizes_ascending, s.sort_sizes_ascending));
	viewing->add(std::make_unique<ui::check_control>(frame, tt.command_view_large_font, s.large_font));
	viewing->add(std::make_unique<ui::check_control>(frame, tt.options_show_shadow, s.show_shadow));
	viewing->add(std::make_unique<ui::check_control>(frame, tt.preview_show_preview, s.raw_preview));
	viewing->add(std::make_unique<ui::check_control>(frame, tt.show_verbose_metadata, s.verbose_metadata));
	viewing->add(std::make_unique<ui::check_control>(frame, tt.options_stop_at_ends, s.stop_at_ends));
	viewing->add(std::make_unique<text_element>(tt.command_zoom_navigator));
	viewing->add(std::make_unique<ui::check_control>(frame, tt.command_zoom_navigator_auto_hide,
	                                                 edit->navigator_auto_hide, true, false, nullptr,
	                                                 radio_group_navigator));
	viewing->add(std::make_unique<ui::check_control>(frame, tt.command_zoom_navigator_off, edit->navigator_off, true,
	                                                 false, nullptr, radio_group_navigator));

	// docs/design.md#selection-and-viewing: what On this day leaves out - folders, each with the folders in it, and
	// people by name - which a search typed never does. Names are not words, so nothing marks them misspelt.
	auto on_this_day = make_section(tt.options_on_this_day_title);
	on_this_day->add(std::make_unique<text_element>(tt.options_on_this_day_help));
	on_this_day->add(std::make_unique<text_element>(tt.collection_options_more_folders));
	on_this_day->add(std::make_unique<ui::folder_picker_control>(frame, edit->on_this_day_folders, true));
	on_this_day->add(std::make_unique<text_element>(tt.options_on_this_day_people));
	on_this_day->add(std::make_unique<ui::multi_line_edit_control>(frame, edit->on_this_day_people, 4, true,
	                                                               std::function<void(std::string_view)>{}, false));

	// Application
	auto application = make_section(tt.options_app_options);
	application->add(std::make_unique<text_element>(tt.command_language));
	application->add(make_chooser(frame, edit->language_name, [edit](ui::select_control* const sel)
	{
		std::vector<ui::command_ptr> result;

		for (const auto& code : installed_languages())
		{
			auto c = std::make_shared<ui::command>();
			c->text = language_name(code);
			c->checked = edit->settings.language == code;
			c->invoke = [edit, sel, code]
			{
				edit->settings.language = code;
				sel->update_text(language_name(code));
			};
			result.emplace_back(std::move(c));
		}

		return result;
	}));
	application->add(std::make_unique<ui::check_control>(frame, tt.options_show_hidden, s.show_hidden));
	if (platform::can_receive_instance_requests())
		application->add(
			std::make_unique<ui::check_control>(frame, tt.options_reuse_existing_window, s.reuse_existing_window));
	application->add(std::make_unique<ui::check_control>(frame, tt.options_show_help_tooltips, s.show_help_tooltips));

	// Confirmations
	auto confirmations = make_section(tt.options_confirmations_title);
	const auto& confirm_deletions_text = wastebasket_text(tt.options_confirm_del, tt.options_confirm_del_trash);
	confirmations->add(std::make_unique<ui::check_control>(frame, confirm_deletions_text, s.confirm_deletions));
	confirmations->add(std::make_unique<ui::check_control>(frame, tt.options_confirm_rotate, s.confirm_rotations));

	// Playback
	auto playback = make_section(tt.options_playback_title);
	playback->add(std::make_unique<ui::check_control>(frame, tt.command_autoplay, s.auto_play));
	playback->add(std::make_unique<ui::check_control>(frame, tt.command_auto_advance, s.auto_advance));
	playback->add(std::make_unique<ui::check_control>(frame, tt.options_last_played_pos, s.last_played_pos));
	playback->add(std::make_unique<ui::check_control>(frame, tt.command_repeat_none, edit->repeat_none, true, false,
	                                                  nullptr, radio_group_repeat));
	playback->add(std::make_unique<ui::check_control>(frame, tt.command_repeat_one, edit->repeat_one, true, false,
	                                                  nullptr, radio_group_repeat));
	playback->add(std::make_unique<ui::check_control>(frame, tt.command_repeat_all, edit->repeat_all, true, false,
	                                                  nullptr, radio_group_repeat));
	playback->add(std::make_unique<text_element>(tt.audio_output_title));
	playback->add(make_chooser(frame, edit->sound_device_name, [edit](ui::select_control* const sel)
	{
		std::vector<ui::command_ptr> result;
		auto devices = platform::list_audio_playback_devices();
		devices.insert(devices.begin(), platform::sound_device{{}, std::string(tt.audio_device_default.sv())});

		for (const auto& d : devices)
		{
			auto c = std::make_shared<ui::command>();
			c->text = d.name;
			c->checked = edit->settings.sound_device == d.id;
			c->invoke = [edit, sel, d]
			{
				edit->settings.sound_device = d.id;
				sel->update_text(d.name);
			};
			result.emplace_back(std::move(c));
		}

		return result;
	}));
	playback->add(std::make_unique<text_element>(tt.option_slideshow_delay));
	playback->add(std::make_unique<ui::slider_row>(std::string_view{}, s.slideshow_delay,
	                                               settings_t::min_slideshow_delay, settings_t::max_slideshow_delay));
	// docs/design.md#keyboard: how far , and . and the wheel over the scrubber jump.
	playback->add(std::make_unique<text_element>(tt.option_seek_step));
	playback->add(std::make_unique<ui::slider_row>(std::string_view{}, s.seek_step, settings_t::min_seek_step,
	                                               settings_t::max_seek_step));

	// docs/design.md#another-screen: the screen Show on another screen uses - Automatic, the first other one, unless
	// one is chosen - and whether a line there names the picture.
	auto other_screen = make_section(tt.command_other_screen);
	other_screen->add(make_chooser(frame, edit->screen_name, [edit](ui::select_control* const sel)
	{
		std::vector<ui::command_ptr> result;
		const auto offer = [&result, &edit, &sel](const std::string& id, const std::string& name)
		{
			auto c = std::make_shared<ui::command>();
			c->text = id.empty() ? std::string(tt.screen_automatic.sv()) : name;
			c->checked = edit->settings.other_screen == id;
			c->invoke = [edit, sel, id, name]
			{
				edit->settings.other_screen = id;
				edit->settings.other_screen_name = name;
				sel->update_text(other_screen_text(edit->settings));
			};
			result.emplace_back(std::move(c));
		};

		offer({}, {});
		auto choices = screen_choices(platform::monitors());
		// One chosen before and not plugged in now is offered by the name it had, so what is chosen can be seen.
		const auto& chosen = edit->settings.other_screen;
		const auto is_chosen = [&chosen](const screen_choice& c)
		{
			return c.id == chosen;
		};
		if (!chosen.empty() && std::ranges::none_of(choices, is_chosen))
			choices.push_back({chosen, edit->settings.other_screen_name});
		for (const auto& choice : choices) offer(choice.id, choice.name);
		return result;
	}));
	other_screen->add(
		std::make_unique<ui::check_control>(frame, tt.command_other_screen_captions, s.other_screen_captions));

	// Subtitles
	auto subtitles = make_section(tt.subtitles_title);
	subtitles->add(std::make_unique<ui::check_control>(frame, tt.subtitle_mode_foreign, edit->subtitles_foreign, true,
	                                                   false, nullptr, radio_group_subtitles));
	subtitles->add(std::make_unique<ui::check_control>(frame, tt.subtitle_mode_always, edit->subtitles_always, true,
	                                                   false, nullptr, radio_group_subtitles));
	subtitles->add(std::make_unique<ui::check_control>(frame, tt.subtitle_mode_off, edit->subtitles_off, true, false,
	                                                   nullptr, radio_group_subtitles));
	subtitles->add(std::make_unique<text_element>(tt.subtitle_language_label));
	subtitles->add(make_chooser(frame, edit->subtitle_language_name, [edit](ui::select_control* const sel)
	{
		std::vector<ui::command_ptr> result;
		std::vector<std::string_view> codes = {{}};
		codes.insert(codes.end(), std::begin(subtitle_languages), std::end(subtitle_languages));

		for (const auto code : codes)
		{
			auto c = std::make_shared<ui::command>();
			c->text = subtitle_language_name(code);
			c->checked = edit->settings.subtitle_language == code;
			c->invoke = [edit, sel, code = std::string(code)]
			{
				edit->settings.subtitle_language = code;
				sel->update_text(subtitle_language_name(code));
			};
			result.emplace_back(std::move(c));
		}

		return result;
	}));

	// What each folder holds and whether its subfolders are in the collection, listed as the folders above change.
	auto folder_list = std::make_unique<collection_folder_list>(edit, frame);
	auto* const folder_list_raw = folder_list.get();
	const auto local_folder_check = [&frame, folder_list_raw](const core::folder_path folder, bool& in_collection)
	{
		return std::make_unique<ui::check_control>(frame, folder.text(), in_collection, false, false,
		                                           [folder_list_raw](const bool) { folder_list_raw->refresh(); });
	};

	// Collection folders
	auto folders = make_section(tt.collection_options_local_folders_title);
	folders->add(std::make_unique<text_element>(tt.collection_info));
	folders->add(std::make_unique<link_element>(tt.more_collection_options_information, [] { help(); }));
	folders->add(local_folder_check(local.pictures, s.collection.pictures));
	folders->add(local_folder_check(local.video, s.collection.video));
	folders->add(local_folder_check(local.music, s.collection.music));

	if (platform::exists(local.onedrive_pictures))
		folders->add(local_folder_check(local.onedrive_pictures, s.collection.onedrive_pictures));
	if (platform::exists(local.onedrive_video))
		folders->add(local_folder_check(local.onedrive_video, s.collection.onedrive_video));
	if (platform::exists(local.onedrive_music))
		folders->add(local_folder_check(local.onedrive_music, s.collection.onedrive_music));
	if (platform::exists(local.dropbox_photos))
		folders->add(local_folder_check(local.dropbox_photos, s.collection.drop_box));

	// Other folders
	auto other_folders = make_section(tt.collection_options_custom_folders_title);
	other_folders->add(std::make_unique<text_element>(tt.collection_options_more_folders));
	other_folders->add(std::make_unique<ui::folder_picker_control>(frame, edit->more_folders, true,
	                                                               [folder_list_raw](const std::string_view)
	{ folder_list_raw->refresh(); }));
	other_folders->add(std::make_unique<text_element>(tt.collection_options_custom_locations_help));
	other_folders->add(std::make_unique<text_element>(tt.collection_options_custom_folders_help));

	// What each folder holds
	auto library = make_section(tt.options_library_types_title);
	library->add(std::make_unique<text_element>(tt.options_library_types_help));
	library->add(std::move(folder_list));
	library->add(std::make_unique<ui::check_control>(frame, tt.options_read_nfo, s.read_nfo));

	// Maintenance
	auto maintenance = make_section(tt.index_maintenance_title);
	maintenance->add(std::make_unique<text_element>(format_index_text(_state)));
	maintenance->add(std::make_unique<text_element>(tt.index_maintenance_help));
	auto compact = ui::push_button(tt.defragment_and_compact, [actions = _actions]
	{
		if (actions.index_maintenance) actions.index_maintenance();
	});
	maintenance->add(std::move(compact));
	// Acts at once, as index maintenance does; the page's copy of the switches follows, so Save does not turn face
	// search on again.
	auto face_search = make_section(tt.command_faces);
	auto photos_switch = std::make_unique<ui::check_control>(frame, tt.face_scan_photos, s.faces.photos);
	auto videos_switch = std::make_unique<ui::check_control>(frame, tt.face_scan_videos, s.faces.videos);
	auto* const photos_raw = photos_switch.get();
	auto* const videos_raw = videos_switch.get();
	face_search->add(std::move(photos_switch));
	face_search->add(std::move(videos_switch));
	face_search->add(std::make_unique<text_element>(tt.face_search_local));
	auto delete_faces = ui::push_button(tt.face_search_delete, [this, photos_raw, videos_raw]
	{
		if (!delete_face_data(_state, _host.owner())) return;
		photos_raw->checked(false);
		videos_raw->checked(false);

		// Done already, as the switches now show, so leaving Options has nothing of it to save or to undo.
		if (_opened)
		{
			auto opened = *_opened;
			opened.faces.photos = false;
			opened.faces.videos = false;
			_opened = std::make_shared<const settings_t>(std::move(opened));
		}
	});
	face_search->add(std::move(delete_faces));

	// Sidebar
	auto sidebar = make_section(tt.options_sidebar_shown_title);
	sidebar->add(std::make_unique<ui::check_control>(frame, tt.command_nav_bar, s.show_sidebar));
	sidebar->add(std::make_unique<ui::check_control>(frame, tt.customize_show_total, s.sidebar.show_total_items));
	sidebar->add(std::make_unique<ui::check_control>(frame, tt.customize_show_history, s.sidebar.show_history));
	sidebar->add(std::make_unique<ui::check_control>(frame, tt.customize_show_world_map, s.sidebar.show_world_map));
	sidebar->add(std::make_unique<ui::check_control>(frame, tt.customize_show_drives, s.sidebar.show_drives));
	sidebar->add(
		std::make_unique<ui::check_control>(frame, tt.customize_show_searches, s.sidebar.show_favorite_searches));
	sidebar->add(std::make_unique<ui::check_control>(frame, tt.customize_show_tags, s.sidebar.show_tags));
	sidebar->add(
		std::make_unique<ui::check_control>(frame, tt.option_favorite_tags, s.sidebar.show_favorite_tags_only));
	sidebar->add(std::make_unique<ui::check_control>(frame, tt.customize_ratings, s.sidebar.show_ratings));
	sidebar->add(std::make_unique<ui::check_control>(frame, tt.customize_labels, s.sidebar.show_labels));
	sidebar->add(std::make_unique<text_element>(tt.customize_history_start_year));
	sidebar->add(std::make_unique<ui::num_control>(frame, std::string_view{}, s.sidebar.history_start_year, true));

	// Favorite searches and tags
	auto searches = make_section(tt.customise_searches_title);
	searches->add(std::make_unique<text_element>(tt.customize_searches_help));
	searches->add(std::make_unique<ui::multi_line_edit_control>(frame, edit->favorite_searches, 12, true,
	                                                            std::function<void(std::string_view)>{}, false));

	auto tags = make_section(tt.customise_tags_title);
	tags->add(std::make_unique<text_element>(tt.customise_tags_help));
	tags->add(std::make_unique<text_element>(tt.help_tag1));
	tags->add(std::make_unique<text_element>(tt.help_tag2));
	tags->add(std::make_unique<ui::multi_line_edit_control>(frame, s.favorite_tags));

	// Saving
	auto saving = make_section(tt.options_save_options);
	saving->add(std::make_unique<ui::check_control>(frame, tt.options_backup_copy, s.create_originals));
	saving->add(std::make_unique<text_element>(tt.options_jpeg_quality));
	saving->add(std::make_unique<ui::slider_row>(std::string_view{}, s.jpeg_save_quality, 0, 100));
	saving->add(std::make_unique<text_element>(tt.options_webp_quality));
	saving->add(std::make_unique<ui::slider_row>(std::string_view{}, s.webp_quality, 1, 100));
	saving->add(std::make_unique<ui::check_control>(frame, tt.lossless_compression, s.webp_lossless));
	saving->add(std::make_unique<text_element>(tt.options_jxl_quality));
	saving->add(std::make_unique<ui::slider_row>(std::string_view{}, s.jxl_quality, 1, 100));
	saving->add(std::make_unique<ui::check_control>(frame, tt.lossless_compression, s.jxl_lossless));
	saving->add(std::make_unique<text_element>(tt.options_avif_quality));
	saving->add(std::make_unique<ui::slider_row>(std::string_view{}, s.avif_quality, 1, 100));
	saving->add(std::make_unique<ui::check_control>(frame, tt.lossless_compression, s.avif_lossless));

	// Advanced
	auto advanced = make_section(tt.options_advanced);
#ifndef DIFFRACTOR_PACKAGE_UPDATES
	advanced->add(std::make_unique<ui::check_control>(frame, tt.options_check_for_update, s.check_for_updates));
#endif
#ifndef WINSTORE
	advanced->add(std::make_unique<ui::check_control>(frame, tt.options_send_crash_reports, s.send_crash_dumps));
#endif
	advanced->add(std::make_unique<ui::check_control>(frame, tt.options_use_gpu, s.use_gpu));
	advanced->add(std::make_unique<ui::check_control>(frame, tt.options_use_gpu_video, s.use_d3d11va));
	advanced->add(std::make_unique<ui::check_control>(frame, tt.options_show_debug_info, s.show_debug_info));

	// The page is in the sections a user looks for, each under a shaded header that names it and says what it
	// covers, with its cards in columns below. The collection comes first: it is the first thing to set up.
	const auto add_section =
		[&result](const icon_index icon, const std::string_view title, const std::string_view info, auto&&... cards)
	{
		auto header = std::make_unique<view_info_element>(icon, title, info);
		auto* const header_raw = header.get();
		auto columns = std::make_unique<options_columns>();
		(columns->add(std::move(cards)), ...);
		result->_controls.emplace_back(std::move(header));
		result->_controls.emplace_back(set_margin(std::move(columns), 8, 8));
		return header_raw;
	};

	add_section(icon_index::set, tt.collection_title, tt.collection_options_info, std::move(folders),
	            std::move(other_folders), std::move(library), std::move(maintenance), std::move(face_search));
	add_section(icon_index::preview, tt.options_section_viewing, tt.options_section_viewing_info, std::move(viewing),
	            std::move(playback), std::move(subtitles), std::move(on_this_day), std::move(other_screen));
	auto* const sidebar_header = add_section(icon_index::navigation, tt.customise_sidebar_title,
	                                         tt.customise_sidebar_desc, std::move(sidebar), std::move(searches),
	                                         std::move(tags));
	add_section(icon_index::edit, tt.options_section_editing, tt.options_section_editing_info, std::move(confirmations),
	            std::move(saving));
	add_section(icon_index::settings, tt.options_section_general, tt.options_section_general_info,
	            std::move(application), std::move(advanced));

	// Opened from the sidebar's own link, the page starts at the Sidebar section; otherwise at the top.
	if (_section == options_section::sidebar)
	{
		result->initial_focus = [result, start = sidebar_header]
		{
			result->_scroller.scroll_offset(*result, 0, std::max(0, start->bounds.top - 8));
		};
	}

	return *result;
}
