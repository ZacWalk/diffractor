// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Command handlers for all user actions. Implements file operations, editing,
// sharing, metadata updates, and other application commands, and registers what each command does.
// The dialogs that are features in their own right are in app_dialogs.cpp.

#include "pch.h"
#include "util_top.h"
#include "model.h"
#include "model_bulk_change.h"
#include "model_index.h"
#include "model_db.h"
#include "model_document.h"
#include "model_tokenizer.h"
#include "ui_controls.h"
#include "ui_dialog.h"
#include "ui_controllers.h"
#include "view_edit.h"
#include "view_movie.h"
#include "view_items.h"
#include "app_match.h"
#include "app_text.h"
#include "app_command_status.h"
#include "app_util.h"
#include "app.h"
#include "view_import.h"
#include "view_locate.h"
#include "view_rename.h"
#include "view_batch.h"
#include "view_sync.h"
#include "view_tags.h"
#include "view_tag_review.h"
#include "view_options.h"
#include "view_explore.h"
#include "view_faces.h"
#include "app_dialogs.h"
#include "app_crash_report.h"

extern bool toggle_details_state;

bool can_process_selection_or_explain(const view_state& s, view_host_base* view, ui::frame& parent,
                                      const std::string_view title, const df::process_items_type type)
{
	const auto can_process = s.can_process_selection_and_mark_errors(view, type);
	if (!can_process.fail()) return true;

	make_dlg(parent)->show_message(icon_index::error, title, can_process.to_string());
	return false;
}

static void zoom_invoke(const view_state& s, ui::frame& /*parent*/)
{
	const auto display = s.display_state();

	if (display && display->can_zoom())
	{
		display->toggle_zoom();
	}
};

static void zoom_fit_invoke(const view_state& s)
{
	if (const auto display = s.display_state(); display && display->can_zoom()) display->zoom(false);
}

static void zoom_fit_variant_invoke(const view_state& s, const df::zoom_scale_mode mode)
{
	if (const auto display = s.display_state(); display && display->can_zoom()) display->zoom_fit_variant(mode);
}

static void zoom_100_invoke(const view_state& s)
{
	if (const auto display = s.display_state(); display && display->can_zoom()) display->zoom_100();
}

static void zoom_toggle_fit_invoke(const view_state& s)
{
	if (const auto display = s.display_state(); display && display->can_zoom()) display->toggle_zoom_fit();
}

static void zoom_step_invoke(const view_state& s, const int direction)
{
	if (const auto display = s.display_state(); display && display->can_zoom()) display->adjust_zoom_scale(direction);
}

static void pin_invoke(view_state& s)
{
	// Only one item is ever held, so the command that reports a pin is held must also release it.
	// Re-pointing it at whatever has focus instead would leave no way back to plain browsing
	// without walking focus to the pinned item first.
	if (s.has_pin())
	{
		s._pin_item.reset();
	}
	else
	{
		s._pin_item = s.focus_item();
	}

	s.invalidate_view(view_invalid::view_layout | view_invalid::view_redraw | view_invalid::command_state);
}

static void edit_invoke(view_state& s)
{
	if (s.can_edit_media())
	{
		s.view_mode(view_type::edit);
	}
}

static void containing_folder_invoke(view_state& s, ui::frame& /*parent*/, view_host_base* view)
{
	const auto i = s.command_item();

	if (i)
	{
		df::unique_paths selection;
		selection.emplace(i->path());
		s.open(view, i->containing(), selection);
	}
}

static void open_in_file_browser_invoke(const view_state& s, ui::frame& parent, view_host_base* view)
{
	if (can_process_selection_or_explain(s, view, parent, tt.open_in_browser_title,
	                                     df::process_items_type::local_file_or_folder))
	{
		const auto f = s.command_item();

		if (f)
		{
			const auto file = std::dynamic_pointer_cast<df::item_element>(f);

			if (file)
			{
				platform::show_in_file_browser(file->path());
			}
		}
	}
}

static void new_folder_invoke(view_state& s, ui::frame& parent, view_host_base* view)
{
	if (!s.search().is_showing_folder()) return;

	int i = 2;
	const auto folder = s.save_path();
	auto new_name = std::string(tt.new_folder_name);
	auto new_path = folder.combine(new_name);

	while (platform::exists(new_path) && i < 100)
	{
		new_name = std::format("{} {}", tt.new_folder_name, i++);
		new_path = folder.combine(new_name);
	}

	const auto create_folder_result = platform::create_folder(new_path);

	if (create_folder_result.failed())
	{
		const auto dlg = make_dlg(parent);
		dlg->show_message(icon_index::folder, tt.new_folder_title, create_folder_result.format_error());
	}
	else
	{
		df::unique_paths selection;
		selection.emplace(new_path);
		s.open(view, s.search(), selection);
	}
}

static void burn_command_invoke(view_state& s, ui::frame& parent, view_host_base* view)
{
	const auto dlg = make_dlg(parent);
	const auto title = tt.burn_title;

	pause_media pause(s);

	if (can_process_selection_or_explain(s, view, parent, title, df::process_items_type::local_file_or_folder))
	{
		const auto items = s.selected_items();
		auto title_control = std::make_unique<ui::title_control2>(dlg->frame(), icon_index::disk, title,
		                                                          format_plural_text(tt.burn_info_fmt, items),
		                                                          std::vector<core::const_surface_ptr>{}, items.size());
		title_control->selection_async(items.thumbs(), items.size(), s._async);
		if (dlg->show_modal({
				set_margin(std::move(title_control)),
				std::make_unique<divider_element>(),
				set_margin(std::make_unique<text_element>(tt.burn_help)),
				std::make_unique<divider_element>(),
				std::make_unique<ui::ok_cancel_control>(dlg->frame(), tt.burn_stage),
			}) == ui::close_result::ok)
		{
			if (!df::burn_to_cd(items.file_paths(true), items.folder_paths()))
			{
				dlg->show_message(icon_index::error, title, tt.burn_failed);
			}
		}
	}
}

static void print_invoke(const view_state& s, ui::frame& parent, view_host_base* view)
{
	if (can_process_selection_or_explain(s, view, parent, tt.print_title, df::process_items_type::local_file))
	{
		const auto& items = s.selected_items();
		platform::print(items.file_paths(false), items.folder_paths());
	}
}

quadd rotate_command_crop_bounds(const sizei dimensions, const core::orientation stored_orientation,
                                 const simple_transform transform, const bool show_rotated)
{
	const auto current_orientation = show_rotated ? stored_orientation : core::orientation::top_left;
	return quadd(dimensions).transform(to_simple_transform_inv(current_orientation)).transform(transform);
}

static void rename_invoke(view_state& s, ui::frame& parent, view_host_base* view)
{
	const auto title = tt.command_rename;
	constexpr auto icon = icon_index::rename;
	const auto dlg = make_dlg(parent);

	pause_media pause(s);

	if (can_process_selection_or_explain(s, view, parent, title, df::process_items_type::local_file_or_folder))
	{
		const auto& items = s.selected_items();

		if (items.size() > 1)
		{
			s.view_mode(view_type::rename);
		}
		else if (items.size() == 1)
		{
			const auto& file_system_items = items.items();
			const auto i = file_system_items[0];
			auto name = i->base_name();
			auto title_control = std::make_unique<ui::title_control2>(dlg->frame(), icon, title,
			                                                          format_plural_text(tt.rename_fmt, items),
			                                                          std::vector<core::const_surface_ptr>{},
			                                                          items.size());
			title_control->selection_async(items.thumbs(), items.size(), s._async);

			if (dlg->show_modal({
					set_margin(std::move(title_control)),
					std::make_unique<divider_element>(),
					set_margin(std::make_unique<text_element>(tt.rename_label)),
					set_margin(std::make_unique<ui::edit_control>(dlg->frame(), name)),
					std::make_unique<divider_element>(),
					std::make_unique<ui::ok_cancel_control>(dlg->frame()),
				}) == ui::close_result::ok)
			{
				detach_file_handles detach(s);

				const auto from_file = i->path();
				const auto from_folder = i->folder();
				const auto result = i->rename(s.item_index, name);

				if (result.failed())
				{
					dlg->show_message(icon_index::error, title, result.format_error(tt.error_rename_failed, {}));
				}
				else
				{
					// docs/design.md#recent-changes: kept as the Rename view keeps its renames, and a change made earlier
					// in the session to the item, or to what a folder holds, follows it to its new name.
					if (i->is_folder())
					{
						if (from_folder != i->folder())
							s.move_changed(std::vector{std::pair{from_folder, i->folder()}});
					}
					else if (from_file != i->path())
					{
						s.move_changed(std::vector{std::pair{from_file, i->path()}});
						s.record_change(icon, title.sv(), {i->path()});
					}

					// The index learns of a rename from the folders it touched. Left to the folder
					// watcher, which covers only the folders shown, a folder renamed from a search kept
					// its old name in the index - its photos out of searches - until the next walk.
					core::unique_folders changed;
					if (i->is_folder())
					{
						changed.emplace(i->folder().parent());
						changed.emplace(i->folder());
					}
					else
					{
						changed.emplace(i->path().folder());
					}
					s.item_index.queue_validate_changed_folders(changed);
				}
			}
		}

		s.invalidate_view(view_invalid::view_layout | view_invalid::group_layout | view_invalid::media_elements |
		                  view_invalid::app_layout);
	}
}

static void file_properties_invoke(const view_state& s, ui::frame& parent, view_host_base* view)
{
	if (can_process_selection_or_explain(s, view, parent, tt.open_properties_title,
	                                     df::process_items_type::local_file_or_folder))
	{
		const auto& items = s.selected_items();
		platform::show_file_properties(items.file_paths(false), items.folder_paths());
	}
}

// The files a copy or move made, kept among the session's recent changes: the items, not the sidecars that went with
// them. What was made comes back one path for each given, in the order given - a collision's new name among them - so a
// moved item changed earlier in the session takes that change to where it landed, and a moved folder the changes of
// everything in it; and what the face book keeps of a moved picture goes with it. An answer that does not pair up pairs
// nothing rather than the wrong things.
static void record_copy_or_move(view_state& s, const icon_index icon, const std::string_view title,
                                const std::vector<core::file_path>& files,
                                const std::vector<core::folder_path>& folders, const core::paths& made,
                                const bool is_move)
{
	const auto pairs = files.size() == made.files.size() && folders.size() == made.folders.size();

	// A sidecar that went with its item counts with it; given on its own, as a related search lists one, it is an item
	// of its own. Told apart by what the index knows of each, before a move takes that knowledge to where it went.
	df::unique_paths went_along;
	if (pairs)
	{
		for (const auto& f : files)
		{
			if (const auto md = s.item_index.find_item(f).metadata.load())
				for (const auto name : core::split(md->sidecars.sv(), true))
					went_along.emplace(f.folder().combine_file(name));
		}
	}

	std::vector<core::file_path> made_items;
	made_items.reserve(made.files.size());
	for (size_t i = 0; i < made.files.size(); ++i)
	{
		if (pairs && went_along.contains(files[i])) continue;
		made_items.emplace_back(made.files[i]);
	}

	if (is_move && pairs)
	{
		std::vector<std::pair<core::folder_path, core::folder_path>> moved_folders;
		moved_folders.reserve(folders.size());
		for (size_t i = 0; i < folders.size(); ++i) moved_folders.emplace_back(folders[i], made.folders[i]);
		s.item_index.paths_moved(moved_folders);
		s.move_changed(moved_folders);

		std::vector<std::pair<core::file_path, core::file_path>> moved;
		moved.reserve(files.size());
		for (size_t i = 0; i < files.size(); ++i) moved.emplace_back(files[i], made.files[i]);
		s.item_index.paths_moved(moved);
		s.move_changed(moved);
	}

	s.record_change(icon, title, std::move(made_items));
}

void record_dropped_files(view_state& s, const icon_index icon, const std::string_view title,
                          const std::vector<core::file_path>& given, const std::vector<bool>& given_is_folder,
                          const core::paths& made, const bool is_move)
{
	if (given.empty() || given.size() != made.files.size() || given.size() != given_is_folder.size())
	{
		s.record_change(icon, title, made.files);
		return;
	}

	std::vector<core::file_path> files;
	std::vector<core::folder_path> folders;
	core::paths landed;

	for (size_t i = 0; i < given.size(); ++i)
	{
		const auto& to = made.files[i];
		if (given_is_folder[i])
		{
			folders.emplace_back(given[i].folder().combine(given[i].name()));
			landed.folders.emplace_back(to.folder().combine(to.name()));
		}
		else
		{
			files.emplace_back(given[i]);
			landed.files.emplace_back(to);
		}
	}

	record_copy_or_move(s, icon, title, files, folders, landed, is_move);
}

std::vector<bool> folders_among(const std::vector<core::file_path>& paths)
{
	std::vector<bool> result;
	result.reserve(paths.size());
	for (const auto& p : paths) result.push_back(platform::is_directory(p.folder().combine(p.name())));
	return result;
}

static void edit_paste_invoke(view_state& s, ui::frame& parent, view_frame& view)
{
	const auto dlg = make_dlg(parent);
	const auto data = platform::clipboard();
	platform::file_op_result result;
	// What a paste is given, as the clipboard lists them, told apart before the paste, which takes cut files away.
	std::vector<bool> given_is_folder;
	std::vector<core::file_path> given;

	if (data->has_drop_files())
	{
		const auto is_move = data->files_description().preferred_drop_effect == platform::drop_effect::move;
		given = data->drop_paths();
		given_is_folder = folders_among(given);

		detach_file_handles detach(s);
		shell_file_operation_ui processing(view, parent);
		result = data->drop_files(s.save_path(), platform::drop_effect::none);
		if (result.success() && (!result.created_files.files.empty() || !result.created_files.folders.empty()))
			detach.keep_display_closed();

		if (result.success())
		{
			record_dropped_files(s, icon_index::edit_paste, tt.command_edit_paste.sv(), given, given_is_folder,
			                     result.created_files, is_move);
		}
	}
	else if (data->has_bitmap())
	{
		auto bitmap = ui_owned(s._async, data->capture_bitmap());
		if (!bitmap)
		{
			result.error_message = tt.platform_text.error_save_image;
		}
		else
		{
			const auto save_path = s.save_path();
			const auto file_name = std::string(tt.pasted_file_name);
			command_status status(s._async, *dlg, icon_index::edit_paste, tt.command_edit_paste, 1);
			const auto results = status.results();

			// The view's frame is the application's, which drains its UI queue before it goes.
			s.queue_async(async_queue::work, [&s, &view, results, bitmap = std::move(bitmap), save_path, file_name]
			{
				auto save_result = bitmap->save(save_path, file_name, true);

				if (save_result.success())
				{
					s.queue_ui([&s, &view, results, created_files = std::move(save_result.created_files)]
					{
						results->complete();
						if (!created_files.files.empty() || !created_files.folders.empty())
						{
							s.record_change(icon_index::edit_paste, tt.command_edit_paste.sv(), created_files.files);
							detach_file_handles detach(s);
							detach.keep_display_closed();
							s.open(&view, s.search(), make_unique_paths(created_files));
						}
					});
				}
				else
				{
					results->abort(core::is_empty(save_result.error_message)
					                   ? std::string(tt.platform_text.error_unknown)
					                   : save_result.error_message);
				}
			});

			results->wait_for_complete();
			return;
		}
	}

	if (result.failed())
	{
		dlg->show_message(icon_index::error, tt.command_edit_paste,
		                  core::is_empty(result.error_message) ? tt.platform_text.error_unknown.sv()
		                                                       : result.error_message);
	}
	else
	{
		s.open(&view, s.search(), make_unique_paths(result.created_files));
	}
}

static void show_flatten_invoke(view_state& s, ui::frame& /*parent*/, view_host_base* view)
{
	const auto current_search = s.search();

	if (current_search.has_selector())
	{
		const auto first_selector = current_search.selectors().front();

		if (first_selector.is_recursive())
		{
			auto a = current_search;
			a.remove_recursive();
			s.open(view, a, {});
		}
		else
		{
			auto a = current_search;
			a.set_recursive(true);
			s.open(view, a, {});
		}
	}
}

static void setting_invoke(const view_state& s, bool& val, const bool new_val)
{
	val = new_val;
	s.invalidate_view(view_invalid::view_layout | view_invalid::group_layout | view_invalid::app_layout);
}

static void zoom_navigator_mode_invoke(const view_state& state, const zoom_navigator_mode mode)
{
	setting.zoom_navigator = mode;
	if (const auto display = state.display_state()) display->mark_zoom_activity();
	state.invalidate_view(view_invalid::view_redraw | view_invalid::controller | view_invalid::options_save);
}

static void rotate_invoke(view_state& s, ui::frame& parent, view_host_base* view, const simple_transform t)
{
	// Rotation rewrites each item in place, so it never needs a save folder. The only
	// precondition is that the selection can be written back, which can_process checks below
	// and which is also what enables the command.
	auto dlg = make_dlg(parent);
	const auto title = t == core::simple_transform::rot_90 ? tt.command_rotate_clockwise
	                                                       : tt.command_rotate_anticlockwise;
	const auto icon = t == core::simple_transform::rot_90 ? icon_index::rotate_clockwise
	                                                      : icon_index::rotate_anticlockwise;

	pause_media pause(s);

	if (can_process_selection_or_explain(s, view, parent, title, df::process_items_type::can_save_pixels))
	{
		const auto& items = s.selected_items();
		const auto is_single = items.size() == 1;

		// A single-item rotation is reviewed only while the user asks for it; rotating several items
		// overwrites several originals at once and is always reviewed.
		if (!is_single || setting.confirm_rotations)
		{
			const auto surfaces = items.thumbnail_surfaces(1);
			bool confirm_single = setting.confirm_rotations;
			auto title_control = std::make_unique<ui::title_control2>(dlg->frame(), icon, title,
			                                                          format_plural_text(tt.rotate_info_fmt, items),
			                                                          std::vector<core::const_surface_ptr>{},
			                                                          items.size());
			title_control->selection_async(items.thumbs(), items.size(), s._async);

			std::vector<view_element_ptr> controls;
			controls.emplace_back(set_margin(std::move(title_control)));
			controls.emplace_back(std::make_unique<divider_element>());

			if (!surfaces.empty())
			{
				controls.emplace_back(std::make_unique<ui::before_after_control>(surfaces.front(), t));
			}

			if (is_single)
			{
				controls.emplace_back(set_margin(
					std::make_unique<ui::check_control>(dlg->frame(), tt.rotate_confirm_single, confirm_single)));
			}

			controls.emplace_back(std::make_unique<divider_element>());
			controls.emplace_back(std::make_unique<ui::ok_cancel_control>(dlg->frame(), tt.button_rotate));

			if (dlg->show_modal(std::move(controls)) != ui::close_result::ok) return;

			if (is_single && confirm_single != setting.confirm_rotations)
			{
				setting.confirm_rotations = confirm_single;
				s.invalidate_view(view_invalid::options_save);
			}
		}

		{
			command_status status(s._async, *dlg, icon, title, items.size());

			batch_edit_spec spec;
			spec.process_type = df::process_items_type::can_save_pixels;
			spec.encode_params = make_file_encode_params();
			// A rotation always changes what is drawn, whether it is stored as an orientation tag or
			// as rotated pixels.
			spec.changes_presentation = true;
			spec.change_icon = icon;
			spec.change_title = title.sv();
			spec.make_edits = [t](const core::file_path path) -> std::optional<item_edits>
			{
				// Only the frame size and stored orientation are needed, and load_image_file derives
				// both from this same scan, so read the header instead of the whole file.
				sizei dimensions{0, 0};
				auto stored_orientation = core::orientation::top_left;
				file_read_stream stream;

				if (stream.open(path))
				{
					const auto info = scan_photo(stream);
					dimensions = info.dimensions();
					stored_orientation = info.orientation;
				}

				if (dimensions.cx <= 0 || dimensions.cy <= 0)
				{
					// Bytes the header scan cannot describe, such as a container carrying a saveable
					// extension; the full load still decodes them.
					files ff;
					const auto load_result = ff.load(path, false);
					if (!load_result.success) return {};
					dimensions = load_result.dimensions();
					stored_orientation = load_result.orientation();
				}

				item_edits result;
				const auto current_orientation = setting.show_rotated ? stored_orientation
				                                                      : core::orientation::top_left;
				const auto crop = rotate_command_crop_bounds(dimensions, stored_orientation, t, setting.show_rotated);

				if (current_orientation != core::orientation::top_left)
				{
					result.metadata.orientation = core::orientation::top_left;
				}

				result.image.crop_bounds(crop);
				return result;
			};

			s.modify_items(status.results(), items.items(), spec, view);
		}
	}
}

static void desktop_background_invoke(view_state& s, ui::frame& parent)
{
	// The picture arrives later, over the window while it is there.
	s.capture_display([&s, parent = parent.id()](const file_load_result& loaded)
	{
		const auto title = tt.command_desktop_background;
		auto dlg = make_dlg(frame_or_none(parent));
		pause_media pause(s);
		if (dlg->show_modal({
				set_margin(std::make_unique<ui::title_control2>(dlg->frame(), icon_index::wallpaper, title,
		                                                        tt.desktop_background_info)),
				std::make_unique<divider_element>(),
				std::make_unique<wallpaper_control>(dlg->frame(), loaded, setting.desktop_background.maximize),
				set_margin(std::make_unique<ui::check_control>(dlg->frame(), tt.maximize_image,
		                                                       setting.desktop_background.maximize, false, false,
		                                                       [&d = dlg->frame()](bool /*checked*/)
		{ d.invalidate(); })),
				std::make_unique<divider_element>(),
				std::make_unique<ui::ok_cancel_control>(dlg->frame()),
			}) == ui::close_result::ok)
		{
			constexpr auto write_extension = ".png";
			const auto write_path = core::file_path(known_path(platform::known_folder::app_data), "wallpaper",
			                                        write_extension);
			const auto path_temp = platform::temp_file(write_extension);
			const auto bounds = platform::desktop_bounds(true);
			const auto screen_extent = bounds.extent();
			const auto max_dim = std::max(screen_extent.cx, screen_extent.cy);
			const auto dimensions = setting.desktop_background.maximize ? sizei(max_dim, max_dim) : screen_extent;
			const auto encode_params = make_file_encode_params();

			command_status status(s._async, *dlg, icon_index::wallpaper, title, 1);
			const auto results = status.results();

			// Writing a screen-sized PNG twice is far too slow to run on the UI thread. Only the
			// wallpaper switch comes back, and a failure is now reported instead of being
			// described as a failed update.
			s.queue_async(async_queue::work, [&s, results, loaded, write_path, path_temp, dimensions, encode_params]
			{
				files ff;
				const image_edits edits(dimensions);
				std::string error;

				if (!ff.save(path_temp, loaded))
				{
					error = str_format(tt.error_create_file_failed_fmt.sv(), path_temp);
				}
				else
				{
					const auto update_result = ff.update(path_temp, write_path, {}, edits, encode_params, false, {});

					if (update_result.failed())
					{
						error = update_result.format_error(
							str_format(tt.error_create_file_failed_fmt.sv(), write_path));
					}
				}

				if (platform::exists(path_temp))
				{
					platform::delete_file(path_temp);
				}

				if (error.empty())
				{
					s.queue_ui([results, write_path]
					{
						df::set_desktop_wallpaper(write_path);
						results->complete();
					});
				}
				else
				{
					results->abort(error);
				}
			});

			results->wait_for_complete();
		}
	});
}

static void capture_invoke(view_state& s, ui::frame& parent)
{
	// Read now, not when the frame arrives: the frame is of this item, so this is the name it has
	// to be offered under. Reading it in the callback named the capture after whatever the display
	// had moved on to. Only the path is kept - the callback waits on the media read thread, which
	// must not end up holding the item itself.
	const auto item = s.command_item();

	if (!item) return;

	// The frame arrives later, over the window while it is there.
	s.capture_display([&s, parent = parent.id(), source_path = item->path()](const file_load_result& lr)
	{
		if (!lr.is_empty())
		{
			auto i = 1;
			const auto save_ext = lr.is_jpeg() ? "jpg" : "png";
			const auto save_folder = s.save_path();
			const auto save_name = source_path.file_name_without_extension();
			auto save_path = core::file_path(save_folder, save_name, save_ext);

			while (platform::exists(save_path))
			{
				save_path = core::file_path(save_folder, std::format("{}-{}", save_name, i++), save_ext);
			}

			if (platform::prompt_for_save_path(save_path, files::picture_save_filters()))
			{
				files ff;

				if (!ff.save(save_path, lr))
				{
					const auto dlg = make_dlg(frame_or_none(parent));
					dlg->show_message(icon_index::error, tt.command_capture, tt.platform_text.error_save_image);
				}
			}
		}
	});
}

static void related_invoke(view_state& s, ui::frame& /*parent*/, view_host_base* view)
{
	const auto i = s.command_item();

	if (i)
	{
		df::related_info r;
		r.load(i);
		s.open(view, df::search_t().related(r), {});
	}
}

static void favorite_tags_invoke(view_state& s, ui::frame& parent)
{
	auto dlg = make_dlg(parent);
	auto favorite_tags = setting.favorite_tags;
	auto edit = std::make_unique<ui::multi_line_edit_control>(dlg->frame(), favorite_tags);
	auto* const edit_raw = edit.get();
	auto content = std::make_unique<ui::group_control>();
	const auto toolbar_refresh = std::make_shared<ui::recommended_words_control::refresh_group::element_type>();
	const auto unique_favorites = [&favorite_tags]
	{
		std::vector<std::string> result;
		core::hash_set<std::string, core::ihash, core::ieq> seen;
		for (const auto tag : core::split(favorite_tags, true))
		{
			if (seen.emplace(tag).second) result.emplace_back(tag);
		}
		return result;
	};
	const auto contains_favorite = [&unique_favorites](const std::string_view tag)
	{
		const auto favorites = unique_favorites();
		return std::ranges::find_if(favorites, [tag](const std::string_view favorite)
		{ return core::icmp(favorite, tag) == 0; }) != favorites.end();
	};
	const auto toggle_favorite = [&favorite_tags, edit_raw, unique_favorites](const std::string_view tag)
	{
		auto favorites = unique_favorites();
		const auto found = std::ranges::find_if(favorites, [tag](const std::string_view favorite)
		{ return core::icmp(favorite, tag) == 0; });
		if (found == favorites.end()) favorites.emplace_back(tag);
		else favorites.erase(found);
		favorite_tags = core::combine(favorites);
		edit_raw->text(favorite_tags);
	};
	favorite_tags = core::combine(unique_favorites());
	edit_raw->text(favorite_tags);

	content->add(set_margin(std::make_unique<text_element>(tt.help_tag1)));
	content->add(set_margin(std::make_unique<text_element>(tt.help_tag2)));
	content->add(std::move(edit));

	df::string_counts common_counts;
	for (const auto& tag : s.item_index.distinct_tags())
	{
		++common_counts[tag.first];
	}
	s.recent_tags.count_strings(common_counts, 1000000);

	const auto common_tags = top_map(common_counts, 20);
	if (!common_tags.empty())
	{
		content->add(std::make_unique<ui::title_control>(tt.tags_common_label));
		content->add(
			set_margin(std::make_unique<ui::recommended_words_control>(dlg->frame(), common_tags, toggle_favorite,
		                                                               contains_favorite, toolbar_refresh)));
	}

	// clang-format off
	static constexpr std::array<std::string_view, 12> workflow_tags = {
		"Approved", "Archive", "Client", "Draft", "Final", "Progress", "Review", "Published",
		"Rejected", "Rights", "Select", "Todo"
	};
	// clang-format on
	std::vector<std::string_view> workflow_suggestions;
	core::hash_set<std::string_view, core::ihash, core::ieq> workflow_seen;
	const auto append_workflow_tag = [&workflow_suggestions, &workflow_seen](const std::string_view tag)
	{
		if (workflow_seen.emplace(tag).second) workflow_suggestions.emplace_back(tag);
	};
	for (const auto tag : core::split(tt.default_favorite_tags, true)) append_workflow_tag(tag);
	for (const auto tag : workflow_tags) append_workflow_tag(tag);
	content->add(std::make_unique<ui::title_control>(tt.tags_workflow_label));
	content->add(
		set_margin(std::make_unique<ui::recommended_words_control>(dlg->frame(), workflow_suggestions, toggle_favorite,
	                                                               contains_favorite, toolbar_refresh)));

	std::vector<view_element_ptr> controls;
	controls.emplace_back(
		set_margin(std::make_unique<ui::title_control2>(dlg->frame(), icon_index::tag, tt.customise_tags_title,
	                                                    tt.customise_tags_help)));
	controls.emplace_back(std::make_unique<divider_element>());
	controls.emplace_back(std::move(content));
	controls.emplace_back(std::make_unique<divider_element>());
	controls.emplace_back(std::make_unique<ui::ok_cancel_control>(dlg->frame()));

	pause_media pause(s);

	// The edit box and the suggestion toolbars all write to the local copy, so Cancel and
	// Escape leave the saved favourites alone.
	if (dlg->show_modal(std::move(controls), {54}, {66}) != ui::close_result::ok) return;

	favorite_tags = core::combine(unique_favorites());
	setting.favorite_tags = favorite_tags;
	s.invalidate_view(view_invalid::sidebar | view_invalid::options_save | view_invalid::command_state |
	                  view_invalid::tooltip);
}

static void rate_items_invoke(view_state& s, ui::frame& parent, view_host_base* view, int r)
{
	auto dlg = make_dlg(parent);
	metadata_edits edits;
	edits.rating = r;

	constexpr auto icon = icon_index::star;
	const auto title = tt.prop_name_rating;
	command_status status(s._async, *dlg, icon, title, s.selected_count());

	s.modify_items(status.results(), icon, title, s.selected_items().items(), edits, view);
}

static void label_items_invoke(view_state& s, ui::frame& parent, view_host_base* view, const std::string_view label)
{
	const auto selected = s.selected_items();
	const auto& items = selected.items();

	// Applying a label the whole selection already carries removes it, so a key repeats the toggle
	// the grading control performs with the pointer and clearing never needs a separate command.
	const auto is_set = !label.empty() && !items.empty() &&
	                    std::ranges::all_of(items, [label](const df::item_element_ptr& i)
	{ return core::icmp(i->label(), label) == 0; });

	auto dlg = make_dlg(parent);
	metadata_edits edits;
	edits.label = is_set ? std::string_view{} : label;

	constexpr auto icon = icon_index::flag;
	const auto title = tt.prop_name_label;
	command_status status(s._async, *dlg, icon, title, items.size());

	s.modify_items(status.results(), icon, title, items, edits, view);
}

static void cut_copy_invoke(const view_state& s, ui::frame& parent, view_host_base* view, const bool is_move)
{
	const auto title = is_move ? tt.command_edit_cut : tt.command_edit_copy;

	if (can_process_selection_or_explain(s, view, parent, title, df::process_items_type::local_file_or_folder))
	{
		const auto& items = s.selected_items();
		const auto item_paths = items.file_paths(true);
		const auto folder_paths = items.folder_paths();

		s.capture_display([item_paths, folder_paths, is_move = is_move](const file_load_result& loaded)
		{ platform::set_clipboard(item_paths, folder_paths, clipboard_image_of(loaded), is_move); });
	}
}

// The selection panel's document has the keyboard from a press on it until a press lands anywhere
// else. Meanwhile Copy takes the text selected in it and Select all selects all of it, and Cut does
// nothing: text that cannot change has nothing to give up, and the file being read must not be cut in
// its place. Without a selection, Copy and Cut act on the items as they always have.
static std::shared_ptr<document_state> document_with_keyboard(const view_state& s)
{
	const auto display = s.display_state();
	if (!display || !display->_document || !display->_document->focused) return nullptr;
	return display->_document;
}

static bool copy_document_selection(const view_state& s)
{
	const auto document = document_with_keyboard(s);
	if (!document || !document->has_selection()) return false;

	// A selection of nothing but a dump's padding is still nothing to copy, and copying it would empty
	// whatever the user had put on the clipboard - which they cannot get back.
	const auto text = document->selected_text(s.display_state()->_selected_item_data);
	if (!text.empty()) platform::set_clipboard(text);
	return true;
}

// The panel's other texts - the description, the metadata's prose - have the keyboard as its document does, and Copy,
// Cut and Select all act on what is selected in them alike.
static ui::selectable_texts_ptr texts_with_keyboard(const view_state& s)
{
	const auto display = s.display_state();
	if (!display || !display->_texts || !display->_texts->focused) return nullptr;
	return display->_texts;
}

static bool copy_text_selection(const view_state& s)
{
	const auto texts = texts_with_keyboard(s);
	if (!texts || !texts->has_selection()) return false;
	platform::set_clipboard(texts->selected_text());
	return true;
}

static void copy_item_path_invoke(const view_state& s)
{
	const auto items = s.selected_items().items();
	std::string paths;

	for (const auto& item : items)
	{
		if (!paths.empty()) paths += "\r\n";
		paths += item->path().pack();
	}

	if (!paths.empty()) platform::set_clipboard(paths);
}

// The user's own folders - home, Desktop, Documents, Downloads, the media folders and the sync clients' - each weighing
// as a recent destination does, and the folders in each, a little. It asks the file system, so a worker reads it.
static df::folder_counts read_destination_places()
{
	using platform::known_folder;
	const auto local = platform::local_folders();
	const core::folder_path places[] = {platform::known_path(known_folder::home),
	                                    local.desktop,
	                                    platform::known_path(known_folder::documents),
	                                    local.downloads,
	                                    local.pictures,
	                                    local.video,
	                                    local.music,
	                                    local.onedrive_pictures,
	                                    local.onedrive_video,
	                                    local.onedrive_music,
	                                    local.dropbox_photos};

	df::folder_counts result;
	for (const auto place : places)
		if (!place.is_empty()) result[place] = 2 << 8;

	core::unique_folders listed;
	for (const auto place : places)
	{
		if (place.is_empty() || !listed.emplace(place).second) continue;

		for (const auto& child : platform::select_folders(core::item_selector(place), setting.show_hidden))
		{
			const auto folder = place.combine(child.name);
			if (!result.contains(folder)) result[folder] = 1 << 6;
		}
	}

	return result;
}

class folder_auto_complete final : public ui::complete_strategy_t
{
	view_state& _state;
	std::shared_ptr<const df::folder_counts> _folders;
	std::shared_ptr<std::atomic_uint64_t> _latest_request = std::make_shared<std::atomic_uint64_t>(0);
	destination_folder_enumerator _enumerate_child_folders;
	destination_places_reader _read_places;
	// The user's own folders, as the first search's worker read them, for the searches after it.
	std::shared_ptr<const df::folder_counts> _places;
	std::vector<core::folder_path> _recents;
	platform::borrowed<ui::auto_complete_match> _selected;
	uint64_t _request_id = 0;
	// The dialog a double-click on a folder answers, as OK does, by id: none for a picker in no dialog.
	ui::frame_id _dialog = 0;
	// Says the folder chosen in the search box, while the box lives.
	std::function<void(const std::string&)> _show_folder;
	// What the worker finds reaches the picker only while it lives.
	platform::ui_scope _scope;

public:
	std::string no_results_message() override { return std::string(tt.type_to_search); }

	explicit folder_auto_complete(view_state& s, std::shared_ptr<const df::folder_counts> folders = {},
	                              destination_folder_enumerator enumerate_child_folders = {},
	                              const ui::frame_id dialog = 0, destination_places_reader read_places = {}) :
		_state(s), _folders(folders ? std::move(folders) : std::make_shared<df::folder_counts>(_state.known_folders())),
		_enumerate_child_folders(std::move(enumerate_child_folders)), _read_places(std::move(read_places)),
		_dialog(dialog)
	{
		resize_to_show_results = false;
		auto_select_first = false;
		folder_select_button = true;
		max_predictions = 12u;

		if (!_enumerate_child_folders)
		{
			_enumerate_child_folders = [](const core::folder_path folder)
			{
				core::folder_paths result;
				const core::item_selector selector(folder);

				for (const auto& fi : platform::select_folders(selector, setting.show_hidden))
				{
					result.emplace_back(folder.combine(fi.name));
				}

				return result;
			};
		}

		auto recents = _state.recent_folders.items();
		std::ranges::reverse(recents);

		if (recents.size() > max_predictions)
		{
			recents.resize(max_predictions);
		}

		for (const auto& i : recents)
		{
			_recents.emplace_back(core::folder_path(i));
		}
	}

	void bind_search_control(ui::search_control& search_control)
	{
		_show_folder = search_control._scope.guard([&search_control](const std::string& text)
		{ search_control.update_edit_text(text); });
	}

	void initialise(std::function<void(ui::auto_complete_results)> complete) override
	{
		search({}, std::move(complete));
	}

	static bool compare_weight(const ui::auto_complete_match_ptr& l, const ui::auto_complete_match_ptr& r)
	{
		const auto diff = l->weight - r->weight;
		return diff == 0 ? core::icmp(l->edit_text(), r->edit_text()) < 0 : diff > 0;
	}

	struct folder_completion_candidate
	{
		core::folder_path folder;
		ui::match_highlights match;
		int weight = 0;
	};

	static void add_candidate(
		core::hash_map<core::folder_path, folder_completion_candidate, core::ihash, core::ieq>& results,
		const core::folder_path folder, ui::match_highlights m, const int weight)
	{
		const auto found = results.find(folder);

		if (found != results.end())
		{
			found->second.weight += weight;
			return;
		}

		results.emplace(folder, folder_completion_candidate{folder, std::move(m), weight});
	}

	// How well a folder's own name answers what was typed - all of it, from the name's start, from the start of a word
	// in it, or within it - a typed path answering by its last part, the name being typed in the folder before it. 0
	// where only the folders above it answer.
	static int name_rank(const std::string_view query, const core::folder_path folder)
	{
		auto typed = core::trim(query);
		if (core::is_path(typed))
		{
			const auto last_slash = core::find_last_slash(typed);
			const core::folder_path typed_in(typed.substr(0, last_slash == 0 ? 1 : last_slash));
			if (folder.parent() != typed_in) return 0;
			typed = typed.substr(last_slash + 1);
		}
		if (typed.empty()) return 0;

		const auto name = folder.name().sv();
		if (core::icmp(name, typed) == 0) return 4;

		auto rank = 0;
		for (const auto word : core::split(typed, true))
		{
			const auto found = word.empty() ? std::string_view::npos : core::ifind(name, word);
			if (found == std::string_view::npos) continue;
			const auto starts_word = found == 0 || !std::isalnum(static_cast<unsigned char>(name[found - 1]));
			rank = std::max(rank, found == 0 ? 3 : starts_word ? 2 : 1);
		}
		return rank;
	}

	static std::vector<folder_completion_candidate> find_matches(
		const std::string& query, const df::folder_counts& folders, const df::folder_counts& places,
		const destination_folder_enumerator& enumerate_child_folders, const size_t max_results,
		const std::function<bool()>& is_stale = {})
	{
		core::hash_map<core::folder_path, folder_completion_candidate, core::ihash, core::ieq> candidates;
		const auto query_parts = core::split(query, true);
		const auto consider = [&candidates, &query_parts](const core::folder_path folder, const int weight)
		{
			ui::match_highlights m;
			if (find_auto_complete(query_parts, folder.text(), true, m))
				add_candidate(candidates, folder, std::move(m), weight);
		};

		for (const auto& folder : folders) consider(folder.first, folder.second);
		for (const auto& place : places) consider(place.first, place.second);

		if (is_stale && is_stale()) return {};

		if (core::is_path(query))
		{
			// The folders in the one a typed path names, and those beside it, whose names its last part may be the
			// start of.
			const core::folder_path folder(query);
			core::folder_paths listed{folder};
			if (const auto parent = folder.parent(); parent != folder && !core::is_path_sep(query.back()))
				listed.emplace_back(parent);

			for (const auto list : listed)
			{
				for (const auto& path : enumerate_child_folders(list))
				{
					const auto known = folders.find(path);
					const auto known_weight = candidates.contains(path) || known == folders.end() ? 0 : known->second;
					consider(path, 10 + known_weight);
				}
			}
		}

		// A folder whose own name answers what was typed comes before one the folders above it answer for; how often
		// it was a destination, or that it is the user's own, orders those that answer alike, and then the shorter.
		constexpr auto most_weight = (1 << 24) - 1;
		std::vector<folder_completion_candidate> results;
		results.reserve(candidates.size());
		for (auto&& candidate : candidates)
		{
			auto& c = candidate.second;
			c.weight = name_rank(query, c.folder) * (most_weight + 1) + std::min(c.weight, most_weight);
			results.emplace_back(std::move(c));
		}

		std::ranges::sort(results, [](const auto& l, const auto& r)
		{
			if (l.weight != r.weight) return l.weight > r.weight;
			if (l.folder.size() != r.folder.size()) return l.folder.size() < r.folder.size();
			return core::icmp(l.folder.text(), r.folder.text()) < 0;
		});

		if (results.size() > max_results) results.resize(max_results);
		return results;
	}

	void search(const std::string& query, const std::function<void(ui::auto_complete_results)> complete) override
	{
		core::assert_true(platform::is_ui_thread());
		const auto request_id = ++_request_id;
		_latest_request->store(request_id, std::memory_order_release);

		if (query.empty())
		{
			ui::auto_complete_results results;

			for (const auto& folder : _recents)
			{
				results.emplace_back(std::make_unique<folder_match>(*this, folder, ui::match_highlights{}, 1, true));
			}

			complete(std::move(results));
		}
		else
		{
			auto folders = _folders;
			auto places = _places;
			auto read_places = _read_places;
			auto latest_request = _latest_request;
			auto enumerate_child_folders = _enumerate_child_folders;
			const auto max_results = max_predictions;
			// What asked for the folders is the search box's, which the worker can let go of last - a stale request
			// returns early - so it goes back to the UI thread to be released.
			auto complete_ui = ui_owned(_state._async,
			                            std::make_shared<std::function<void(ui::auto_complete_results)>>(complete));
			auto found_folders = _scope.guard(
				[this, request_id, complete_ui = std::move(complete_ui)](std::vector<folder_completion_candidate> found,
			                                                             std::shared_ptr<const df::folder_counts> read)
			{
				if (!_places) _places = std::move(read);
				if (_request_id != request_id) return;

				ui::auto_complete_results results;
				results.reserve(found.size());

				for (auto& candidate : found)
				{
					results.emplace_back(std::make_unique<folder_match>(*this, candidate.folder,
					                                                    std::move(candidate.match), candidate.weight,
					                                                    true));
				}

				(*complete_ui)(std::move(results));
			});

			_state.queue_async(async_queue::work, [&s = _state, found_folders = std::move(found_folders), query,
			                                       folders = std::move(folders), places = std::move(places),
			                                       read_places = std::move(read_places),
			                                       enumerate_child_folders = std::move(enumerate_child_folders),
			                                       latest_request, max_results, request_id]
			{
				const auto is_stale = [latest_request, request_id]
				{
					return latest_request->load(std::memory_order_acquire) != request_id;
				};

				if (is_stale()) return;

				// The user's own folders are read once, by the first search to need them, and handed back for the rest.
				const auto own = places ? places
				                        : std::make_shared<const df::folder_counts>(read_places ? read_places()
				                                                                                : df::folder_counts{});
				auto found = find_matches(query, *folders, *own, enumerate_child_folders, max_results, is_stale);

				s.queue_ui([found_folders, found = std::move(found), own]() mutable
				{ found_folders(std::move(found), own); });
			});
		}
	}

	void selected(ui::auto_complete_match* const i, const select_type st) override
	{
		_selected = i;

		if (_show_folder && i) _show_folder(i->edit_text());

		// A folder double-clicked is the destination chosen, as it is typed and OK pressed.
		if (i && st == select_type::double_click)
		{
			if (auto* const dialog = ui::find_window_frame(_dialog)) dialog->close(false);
		}
	}

	ui::auto_complete_match* selected() const override { return _selected.get(); }
};

std::unique_ptr<ui::complete_strategy_t> make_destination_folder_auto_complete_for_test(
	view_state& state, std::shared_ptr<const df::folder_counts> folders,
	destination_folder_enumerator enumerate_child_folders, const ui::frame_id dialog,
	destination_places_reader read_places)
{
	return std::make_unique<folder_auto_complete>(state, std::move(folders), std::move(enumerate_child_folders), dialog,
	                                              std::move(read_places));
}

core::file_path selected_external_tool_target(const df::item_set& selected_items)
{
	if (selected_items.size() != 1 || selected_items.has_folders()) return {};
	return selected_items.items().front()->path();
}

static void copy_move_invoke(view_state& s, ui::frame& parent, view_frame& view, const bool is_move)
{
	const auto title = is_move ? tt.command_move : tt.command_copy;
	const auto icon = is_move ? icon_index::move_to_folder : icon_index::copy_to_folder;
	auto dlg = make_dlg(parent);

	pause_media pause(s);

	if (can_process_selection_or_explain(s, &view, parent, title, df::process_items_type::local_file_or_folder))
	{
		// Opening with an empty box means OK fails on the state the dialog itself started in,
		// so it starts on the destination last used.
		std::string text = s.recent_folders.items().empty() ? std::string{} : s.recent_folders.items().back();

		folder_auto_complete auto_complete(s, nullptr, destination_folder_enumerator{}, dlg->frame().id(),
		                                   read_destination_places);
		auto search_control = std::make_unique<ui::search_control>(dlg->frame(), text, auto_complete);
		auto_complete.bind_search_control(*search_control);

		const auto& items = s.selected_items();
		const auto items_message = format_plural_text(is_move ? tt.move_fmt : tt.copy_fmt, items);
		auto title_control = std::make_unique<ui::title_control2>(dlg->frame(), icon, title, items_message,
		                                                          std::vector<core::const_surface_ptr>{}, items.size());
		title_control->selection_async(items.thumbs(), items.size(), s._async);

		if (ui::close_result::ok ==
		    dlg->show_modal(
				{
					set_margin(std::move(title_control)),
					std::make_unique<divider_element>(),
					std::move(search_control),
					std::make_unique<ui::check_control>(dlg->frame(), tt.open_dest, setting.show_results),
					std::make_unique<divider_element>(),
					std::make_unique<ui::ok_cancel_control>(dlg->frame()),
				},
				{66}))
		{
			core::folder_path write_folder(text);

			if (!write_folder.is_qualified())
			{
				dlg->show_message(icon_index::error, title, str_format(tt.is_not_valid_folder_fmt.sv(), write_folder));
			}
			else if (const auto create_folder_result = platform::create_folder(write_folder);
			         create_folder_result.failed())
			{
				dlg->show_message(icon_index::error, title,
				                  create_folder_result.format_error(
									  str_format(tt.failed_to_create_folder_fmt.sv(), write_folder)));
			}
			else
			{
				// The shell would silently auto-rename every collision, so a user who meant to replace
				// got a second copy and no way to say otherwise. Name the collisions and let them
				// choose, defaulting to the option that cannot destroy anything.
				auto replace_existing = false;
				const auto collisions = check_overwrite(write_folder, items, {});

				if (!collisions.empty())
				{
					const auto collision_dlg = make_dlg(parent);
					auto policy = collision_policy::auto_rename;

					std::vector<view_element_ptr> collision_controls;
					collision_controls.emplace_back(set_margin(
						std::make_unique<ui::title_control2>(collision_dlg->frame(), icon, title,
					                                         format_plural_text(tt.would_overwrite_fmt, collisions))));
					collision_controls.emplace_back(
						create_collision_policy_control(collision_dlg->frame(), policy, [] {}, true, false));
					collision_controls.emplace_back(std::make_unique<divider_element>());
					collision_controls.emplace_back(std::make_unique<ui::ok_cancel_control>(collision_dlg->frame()));

					if (collision_dlg->show_modal(std::move(collision_controls)) != ui::close_result::ok) return;
					replace_existing = policy == collision_policy::replace;
				}

				// A move empties the folders it came from, and only the destination was ever reported.
				// A search that names no folder is not watched, so it would keep listing what moved.
				core::unique_folders sources;
				df::item_element_ptr next;

				if (is_move)
				{
					for (const auto& path : items.file_paths(true)) sources.emplace(path.folder());
					for (const auto& path : items.folder_paths()) sources.emplace(path.parent());

					// #250: what the cursor should settle on once the set has gone, taken before the
					// operation because afterwards the items are no longer in the listing to step from.
					next = s.next_unselected_item();
				}

				auto moved_away = false;

				{
					detach_file_handles detach(s);
					shell_file_operation_ui processing(view, parent);

					const auto files = items.file_paths(true);
					const auto folders = items.folder_paths();
					const auto result = platform::move_or_copy(files, folders, write_folder, is_move, replace_existing);

					if (result.success())
					{
						s.recent_folders.add(write_folder.text());
						s.item_index.queue_scan_folder(write_folder);
						if (!sources.empty()) s.item_index.queue_validate_changed_folders(sources);
						record_copy_or_move(s, icon, title, files, folders, result.created_files, is_move);

						if (setting.show_results)
						{
							detach.keep_display_closed();
							s.open(&view, df::search_t().add_selector(write_folder),
							       make_unique_paths(result.created_files));
						}
						else if (is_move)
						{
							moved_away = true;
							// The display moves on with the cursor below rather than reopening a file that has gone.
							if (s.displays_one_of(items)) detach.keep_display_closed();
						}
					}
					else
					{
						// A run that stopped part way has still changed what it reached: the files it put
						// in the destination and, for a move, the folders it took them from. The index
						// learns of both either way, or those files stay out of every listing until
						// something else happens to rescan there.
						s.item_index.queue_scan_folder(write_folder);
						if (!sources.empty()) s.item_index.queue_validate_changed_folders(sources);

						if (result.code != platform::file_op_result_code::cancelled)
						{
							dlg->show_message(icon_index::error, title, result.format_error());
						}
					}
				}

				// #265: what moved leaves the listing where it stood and the cursor lands on what followed the set
				// (#250), rather than the search running again: a search the index answers would list the files at
				// their old paths until the index caught up (#249). The validation above still follows, and the
				// refresh it asks for lists them again wherever the search still finds them. After the guard has
				// let go, so the item landed on plays as a selected one does.
				if (moved_away) s.remove_items(&view, items, next);
			}
		}
	}
}

static void repeat_mode_toggle(const view_state& s, ui::frame& /*parent*/)
{
	auto m = setting.repeat;

	if (m == repeat_mode::repeat_all)
	{
		m = repeat_mode::repeat_one;
	}
	else if (m == repeat_mode::repeat_one)
	{
		m = repeat_mode::repeat_none;
	}
	else
	{
		m = repeat_mode::repeat_all;
	}

	setting.repeat = m;
	s.invalidate_view(view_invalid::tooltip | view_invalid::view_redraw | view_invalid::command_state);
}

static void font_invoke(const view_state& s, ui::frame& /*parent*/)
{
	setting.large_font = !setting.large_font;
	s.invalidate_view(view_invalid::visual_options);
}

static void toggle_layout_scale_invoke(view_state& /*s*/, ui::frame& /*parent*/)
{
	setting.step_item_scale(1, true);
}

static void toggle_details_invoke(const view_state& s, const bool only_toggle_selected)
{
	const auto sel = s.selected_item_group();

	if (only_toggle_selected)
	{
		if (sel.group)
		{
			sel.group->toggle_display();
		}
	}
	else
	{
		toggle_details_state = !toggle_details_state;
		const auto new_display = toggle_details_state ? df::item_group_display::detail : df::item_group_display::icons;

		for (const auto& g : s.groups())
		{
			g->display(new_display);

			// Persist the choice per media type so a subsequent search (e.g. clicking a
			// sidebar tag) recreates the groups with the same display instead of reverting. (#229)
			setting.set_detail_display(g->_key.type, new_display == df::item_group_display::detail);
		}

		s.invalidate_view(view_invalid::command_state);
	}
}

class open_with_auto_complete final : public ui::complete_strategy_t
{
	struct entry
	{
		std::string name;
		std::function<void(const std::vector<core::file_path>& files, const std::vector<core::folder_path>& folders)>
			invoke;
		int weight = 0;
	};

	class open_with_match final : public ui::auto_complete_match
	{
	public:
		entry _handler;
		ui::match_highlights _match;
		open_with_auto_complete& _parent;

		open_with_match(open_with_auto_complete& parent, entry h) :
			auto_complete_match(view_element_style::can_invoke), _handler(std::move(h)), _parent(parent)
		{
		}

		open_with_match(open_with_auto_complete& parent, entry h, ui::match_highlights match) :
			auto_complete_match(view_element_style::can_invoke), _handler(std::move(h)), _match(std::move(match)),
			_parent(parent)
		{
		}

		std::string edit_text() const override { return _handler.name; }

		void render(render::draw_context& dc, const pointi element_offset) const override
		{
			const auto logical_bounds = bounds.offset(element_offset);
			const auto bg_color = calc_background_color(dc);

			if (bg_color.a > 0.0f)
			{
				const auto pad = padding * dc.scale_factor;
				dc.draw_rounded_rect(logical_bounds.inflate(pad.cx, pad.cy), bg_color, dc.padding1);
			}

			const auto highlight_clr = core::color(ui::style::colors.dialog_selected_text, dc.colors.alpha);
			const auto clr = core::color(dc.colors.foreground, dc.colors.alpha);
			const auto highlights = make_highlights(_match, highlight_clr);

			dc.draw_text(_handler.name, highlights, logical_bounds, render::font_face::dialog,
			             render::text_style::single_line, clr, {});
		}

		void dispatch_event(const view_element_event& event) override
		{
			if (event.type == view_element_event_type::click)
			{
				_parent.selected(this, select_type::click);
			}
			else if (event.type == view_element_event_type::double_click)
			{
				_parent.selected(this, select_type::double_click);
			}
		}

		view_controller_ptr controller_from_location(ui::element_host& host, const pointi loc,
		                                             const pointi element_offset, hit_test_context& ctx) override
		{
			return default_controller_from_location(*this, host, loc, element_offset, ctx);
		}
	};

	using open_with_match_ptr = std::unique_ptr<open_with_match>;

	core::hash_map<std::string, entry, core::ihash, core::ieq> _handlers;

	view_state& _state;
	platform::borrowed<ui::auto_complete_match> _selected;
	std::optional<entry> _selected_handler;
	std::vector<command_info_ptr> _cmds;
	// The dialog the picker is in, which outlives it: the picker is its search box's, and the asking function's
	// while the dialog is.
	ui::dialog_frame& _parent;
	std::shared_ptr<df::item_set> _items;

public:
	std::string no_results_message() override { return std::string(tt.type_to_search); }

	open_with_auto_complete(view_state& s, std::shared_ptr<df::item_set> items, ui::dialog_frame& parent,
	                        std::vector<command_info_ptr> cmds) :
		_state(s), _cmds(std::move(cmds)), _parent(parent), _items(std::move(items))
	{
		resize_to_show_results = false;
		max_predictions = 20u;
	}

	void initialise(const std::function<void(ui::auto_complete_results)> complete) override
	{
		for (const auto& c : _cmds)
		{
			if (!c->enable) continue;

			const auto name = c->text;
			core::assert_true(!core::is_empty(name));

			entry h;
			h.name = std::format("{} ({})", name, tt.open_with_tool);
			h.invoke =
				[c](const std::vector<core::file_path>& /*files*/, const std::vector<core::folder_path>& /*folders*/)
			{
				c->invoke();
			};
			h.weight = 1;
			_handlers[c->text] = h;
		}

		if (_items->single_file_extension())
		{
			const auto first_item = _items->items().front();
			const auto ext = first_item->extension();

			const auto platform_handlers = platform::assoc_handlers(ext);

			for (const auto& h : platform_handlers)
			{
				entry e;
				e.name = std::format("{} ({})", h.name, tt.open_with_app);
				e.invoke = h.invoke;
				e.weight = h.weight;
				_handlers[h.name] = e;
			}
		}

		df::string_counts counts;
		_state.recent_apps.count_strings(counts, 1);

		for (const auto& c : counts)
		{
			const auto found = _handlers.find(c.first);

			if (found != _handlers.cend())
			{
				found->second.weight += c.second;
			}
		}

		search({}, complete);
	}

	static bool compare_weight(const open_with_match_ptr& l, const open_with_match_ptr& r)
	{
		const auto diff = l->_handler.weight - r->_handler.weight;
		return diff == 0 ? core::icmp(l->_handler.name, r->_handler.name) < 0 : diff < 0;
	}

	void search(const std::string& query, const std::function<void(ui::auto_complete_results)> complete) override
	{
		std::vector<open_with_match_ptr> results;

		if (core::is_empty(query))
		{
			for (const auto& i : _handlers)
			{
				results.emplace_back(std::make_unique<open_with_match>(*this, i.second));
			}
		}
		else
		{
			const auto query_parts = core::split(query, true);

			for (const auto& i : _handlers)
			{
				ui::match_highlights m;

				if (find_auto_complete(query_parts, i.first, false, m))
				{
					results.emplace_back(std::make_unique<open_with_match>(*this, i.second, m));
				}
			}
		}

		std::ranges::sort(results, compare_weight);
		core::assert_true(platform::is_ui_thread());
		ui::auto_complete_results matches;
		matches.reserve(results.size());
		for (auto& r : results) matches.emplace_back(std::move(r));
		complete(std::move(matches));
	}

	void selected(ui::auto_complete_match* const i, const select_type st) override
	{
		_selected = i;
		if (const auto* const match = dynamic_cast<const open_with_match*>(i)) _selected_handler = match->_handler;
		else _selected_handler.reset();

		if (st == select_type::click || st == select_type::double_click)
		{
			_parent.close(false);
		}
	}

	ui::auto_complete_match* selected() const override { return _selected.get(); }

	void invoke() const
	{
		if (_selected_handler)
		{
			if (_selected_handler->invoke)
			{
				_selected_handler->invoke(_items->file_paths(false), _items->folder_paths());
			}

			_state.recent_apps.add(_selected_handler->name);
		}
	}
};

static void open_with_invoke(view_state& s, ui::frame& parent, view_host_base* view, commands_map& commands)
{
	const auto title = tt.open_with_app_tool;
	const auto dlg = make_dlg(parent);

	pause_media pause(s);

	if (can_process_selection_or_explain(s, view, parent, title, df::process_items_type::local_file_or_folder))
	{
		std::vector<command_info_ptr> cmds = {
			commands[commands::tool_locate],
			commands[commands::tool_adjust_date],
			commands[commands::tool_burn],
			commands[commands::tool_convert],
			commands[commands::tool_desktop_background],
			commands[commands::tool_share],
			commands[commands::print],
			commands[commands::tool_rotate_anticlockwise],
			commands[commands::tool_rotate_clockwise],
			commands[commands::tool_edit_metadata],
		};

		const auto selected_items = std::make_shared<df::item_set>(s.selected_items());
		open_with_auto_complete complete(s, selected_items, dlg->frame(), cmds);

		std::string text;
		if (ui::close_result::ok == dlg->show_modal({
										set_margin(std::make_unique<ui::title_control>(icon_index::next, title)),
										std::make_unique<ui::search_control>(dlg->frame(), text, complete),
										std::make_unique<divider_element>(),
										std::make_unique<ui::ok_cancel_control>(dlg->frame()),
									}))
		{
			dlg->frame().show(false);
			complete.invoke();
		}
	}
}

static std::string format_drive_details(const platform::drive_t& d)
{
	std::vector<std::string> parts;

	if (!d.vol_name.empty())
	{
		parts.emplace_back(std::format("{}: {}", tt_prep(tt.disk_label.sv()), d.vol_name));
	}

	// Capacity is zero for a card reader or optical drive with no media inserted.
	if (d.capacity.is_valid())
	{
		parts.emplace_back(std::format("{}: {}", tt_prep(tt.disk_capacity.sv()), platform::format_size(d.capacity)));
		parts.emplace_back(std::format("{}: {}", tt_prep(tt.disk_used.sv()), platform::format_size(d.used)));
	}

	if (!d.file_system.empty())
	{
		parts.emplace_back(std::format("{}: {}", tt_prep(tt.disk_system.sv()), d.file_system));
	}

	return core::combine(parts, ", ", false);
}

static void show_eject_dialog(view_state& s, ui::frame& parent, const platform::drives& drives)
{
	const auto title = tt.command_eject;
	constexpr auto icon = icon_index::eject;
	auto dlg = make_dlg(parent);

	std::vector<view_element_ptr> controls;
	controls.emplace_back(set_margin(std::make_unique<ui::title_control2>(dlg->frame(), icon, title, tt.eject_help)));
	controls.emplace_back(std::make_unique<divider_element>());

	// Recorded by a drive button, reported once the dialog has closed. Showing a message from this
	// frame while it is inside show_modal would destroy the controls of the running button.
	const auto failed_drive = std::make_shared<std::string>();
	const auto ejecting = std::make_shared<bool>(false);
	auto found_removable = false;

	for (const auto& d : drives)
	{
		if (d.type != platform::drive_type::removable)
		{
			continue;
		}

		found_removable = true;

		// The ejection answers once it has finished, to the dialog while it is there.
		controls.emplace_back(
			std::make_unique<ui::button_control>(dlg->frame(), drive_icon(d.type),
		                                         str_format(tt.eject_title_fmt.sv(), d.name), format_drive_details(d),
		                                         [&s, &eject_dialog = *dlg, path = core::folder_path(d.name),
		                                          name = d.name, failed_drive, ejecting]
		{
			if (*ejecting) return;
			*ejecting = true;

			auto ejected = eject_dialog._scope.guard([&eject_dialog, name, failed_drive](const bool success)
			{
				if (!success) *failed_drive = name;
				eject_dialog.frame().close(!success);
			});

			s.queue_async(async_queue::work, [&s, ejected = std::move(ejected), path]
			{
				const auto success = platform::eject(path);
				s.queue_ui([ejected, success]() mutable { ejected(success); });
			});
		}));
	}

	if (!found_removable)
	{
		controls.emplace_back(set_margin(std::make_unique<text_element>(tt.eject_none_found)));
	}

	controls.emplace_back(std::make_unique<divider_element>());
	controls.emplace_back(std::make_unique<ui::close_control>(dlg->frame()));

	{
		pause_media pause(s);
		dlg->show_modal(std::move(controls));
	}

	if (!failed_drive->empty())
	{
		dlg.reset();
		make_dlg(parent)->show_message(icon_index::error, title, str_format(tt.eject_failed_fmt.sv(), *failed_drive));
	}
}

static void eject_invoke(view_state& s, ui::frame& parent, std::function<void()> complete)
{
	// The command is absent where eject cannot work; this keeps a route that skips its state from listing drives
	// that eject is bound to fail on.
	if (!platform::can_eject())
	{
		if (complete) complete();
		return;
	}

	// The drives are found off the UI thread, and the dialog shown over the window that asked while it is there.
	s.queue_async(async_queue::work, [&s, parent = parent.id(), complete = std::move(complete)]() mutable
	{
		auto drives = platform::scan_drives();

		s.queue_ui([&s, parent, drives = std::move(drives), complete = std::move(complete)]
		{
			if (auto* const parent_frame = ui::find_frame(parent)) show_eject_dialog(s, *parent_frame, drives);
			if (complete) complete();
		});
	});
}

static void scan_invoke(view_state& s, ui::frame& parent, view_host_base* view)
{
	const auto scan_result = df::scan(s.save_path());

	if (scan_result.success)
	{
		df::unique_paths selection;
		selection.emplace(scan_result.saved_file_path);
		s.open(view, s.search(), selection);
	}
	else
	{
		const auto dlg = make_dlg(parent);
		dlg->show_message(icon_index::error, tt.command_scan,
		                  std::format("{}\n{}", tt.scan_failed, scan_result.error_message));
	}
};

static void browse_parent_invoke(view_state& s, view_host_base* view)
{
	if (s.view_mode() != view_type::items)
	{
		s.view_mode(view_type::items);
	}
	else
	{
		const auto parent = s.parent_search();

		if (!parent.parent.is_empty())
		{
			s.open(view, parent.parent, make_unique_paths(parent.selection));
		}
	}
}

static void favorite_invoke(view_state& state, ui::frame& parent)
{
	const auto search = state.search();

	if (state.search_is_favorite())
	{
		// Every copy goes, which also clears up any an earlier build made. Headings stay where they are.
		std::erase_if(setting.favorite_searches, [&search](const favorite_search& favorite)
		{ return !favorite.heading && !core::is_empty(favorite.path) && search.can_be_read_from(favorite.path); });
	}
	else
	{
		auto dlg = make_dlg(parent);
		auto& dlg_parent = dlg->frame();

		const auto text = str_format(tt.favorite_add_fmt.sv(), search.text());
		std::string title_text;

		if (search.selectors().size() == 1)
		{
			title_text = search.selectors().front().folder().name();
		}

		pause_media pause(state);

		if (dlg->show_modal({
				set_margin(std::make_unique<ui::title_control>(icon_index::star_solid, tt.command_favorite)),
				std::make_unique<divider_element>(),
				set_margin(std::make_unique<text_element>(text)),
				set_margin(std::make_unique<text_element>(tt.favorite_title)),
				set_margin(std::make_unique<ui::edit_control>(dlg_parent, title_text)),
				std::make_unique<divider_element>(),
				std::make_unique<ui::ok_cancel_control>(dlg->frame()),
			}) != ui::close_result::ok)
			return;

		// A new favourite joins the end of the list, after the last of the user's groups.
		setting.favorite_searches.push_back({title_text, search.text()});
	}

	state.invalidate_view(view_invalid::sidebar | view_invalid::command_state);
	state.update_search_is_favorite_or_collection_root();
}

namespace
{
	struct command_entry
	{
		commands id;
		std::string_view name;
	};

	// One name a command: its identifier, so the table reads against the enumeration line for line.
	constexpr command_entry command_names[] = {
		{commands::browse_back, "browse_back"},
		{commands::browse_forward, "browse_forward"},
		{commands::browse_next_folder, "browse_next_folder"},
		{commands::browse_next_group, "browse_next_group"},
		{commands::browse_next_item, "browse_next_item"},
		{commands::browse_next_item_extend, "browse_next_item_extend"},
		{commands::browse_open_containingfolder, "browse_open_containingfolder"},
		{commands::browse_open_googlemap, "browse_open_googlemap"},
		{commands::browse_open_in_file_browser, "browse_open_in_file_browser"},
		{commands::browse_parent, "browse_parent"},
		{commands::browse_previous_folder, "browse_previous_folder"},
		{commands::browse_previous_group, "browse_previous_group"},
		{commands::browse_previous_item, "browse_previous_item"},
		{commands::browse_previous_item_extend, "browse_previous_item_extend"},
		{commands::browse_recursive, "browse_recursive"},
		{commands::browse_search, "browse_search"},
		{commands::edit_copy, "edit_copy"},
		{commands::edit_copy_item_path, "edit_copy_item_path"},
		{commands::edit_cut, "edit_cut"},
		{commands::edit_item_auto_color, "edit_item_auto_color"},
		{commands::edit_item_auto_document, "edit_item_auto_document"},
		{commands::edit_item_auto_straighten, "edit_item_auto_straighten"},
		{commands::edit_item_preview, "edit_item_preview"},
		{commands::edit_item_color_reset, "edit_item_color_reset"},
		{commands::edit_item_save, "edit_item_save"},
		{commands::edit_item_save_and_next, "edit_item_save_and_next"},
		{commands::edit_item_save_and_prev, "edit_item_save_and_prev"},
		{commands::edit_item_save_as, "edit_item_save_as"},
		{commands::edit_paste, "edit_paste"},
		{commands::english, "english"},
		{commands::exit, "exit"},
		{commands::explore, "explore"},
		{commands::explore_item, "explore_item"},
		{commands::explore_places, "explore_places"},
		{commands::explore_calendar, "explore_calendar"},
		{commands::face_confirm, "face_confirm"},
		{commands::face_delete, "face_delete"},
		{commands::face_export, "face_export"},
		{commands::face_open_in_folder, "face_open_in_folder"},
		{commands::face_hide, "face_hide"},
		{commands::face_import, "face_import"},
		{commands::face_name, "face_name"},
		{commands::face_name_picture, "face_name_picture"},
		{commands::face_not_a_face, "face_not_a_face"},
		{commands::face_reject, "face_reject"},
		{commands::face_rename_person, "face_rename_person"},
		{commands::face_person_search, "face_person_search"},
		{commands::face_person_years, "face_person_years"},
		{commands::face_save_names, "face_save_names"},
		{commands::face_search, "face_search"},
		{commands::face_show_again, "face_show_again"},
		{commands::face_follow_placement, "face_follow_placement"},
		{commands::face_undo_placement, "face_undo_placement"},
		{commands::faces, "faces"},
		{commands::favorite, "favorite"},
		{commands::favorite_tags, "favorite_tags"},
		{commands::filter_items, "filter_items"},
		{commands::filter_audio, "filter_audio"},
		{commands::filter_photos, "filter_photos"},
		{commands::filter_videos, "filter_videos"},
		{commands::group_album, "group_album"},
		{commands::group_artist, "group_artist"},
		{commands::group_aspect_ratio, "group_aspect_ratio"},
		{commands::group_camera, "group_camera"},
		{commands::group_created, "group_created"},
		{commands::group_original, "group_original"},
		{commands::group_extension, "group_extension"},
		{commands::group_file_type, "group_file_type"},
		{commands::group_folder, "group_folder"},
		{commands::group_genre, "group_genre"},
		{commands::group_location, "group_location"},
		{commands::group_modified, "group_modified"},
		{commands::group_pixels, "group_pixels"},
		{commands::group_presence, "group_presence"},
		{commands::group_rating, "group_rating"},
		{commands::group_shuffle, "group_shuffle"},
		{commands::group_size, "group_size"},
		{commands::group_toggle, "group_toggle"},
		{commands::group_year, "group_year"},
		{commands::import_analyze, "import_analyze"},
		{commands::import_run, "import_run"},
		{commands::locate_run, "locate_run"},
		{commands::locate_undo, "locate_undo"},
#ifndef DIFFRACTOR_PACKAGE_UPDATES
		{commands::info_new_version, "info_new_version"},
		{commands::info_check_for_updates, "info_check_for_updates"},
#endif
		{commands::keyboard, "keyboard"},
		{commands::label_approved, "label_approved"},
		{commands::label_none, "label_none"},
		{commands::label_review, "label_review"},
		{commands::label_second, "label_second"},
		{commands::label_select, "label_select"},
		{commands::label_to_do, "label_to_do"},
		{commands::large_font, "large_font"},
		{commands::menu_display_options, "menu_display_options"},
		{commands::menu_zoom, "menu_zoom"},
		{commands::menu_zoom_navigator, "menu_zoom_navigator"},
		{commands::menu_group, "menu_group"},
		{commands::menu_group_toolbar, "menu_group_toolbar"},
		{commands::menu_language, "menu_language"},
		{commands::menu_main, "menu_main"},
		{commands::menu_bar_more, "menu_bar_more"},
		{commands::menu_navigate, "menu_navigate"},
		{commands::menu_open, "menu_open"},
		{commands::menu_open_status, "menu_open_status"},
		{commands::menu_options, "menu_options"},
		{commands::menu_playback, "menu_playback"},
		{commands::menu_rate_or_label, "menu_rate_or_label"},
		{commands::menu_recent_changes, "menu_recent_changes"},
		{commands::menu_select, "menu_select"},
		{commands::menu_tools, "menu_tools"},
		{commands::menu_tools_toolbar, "menu_tools_toolbar"},
		{commands::option_highlight_large_items, "option_highlight_large_items"},
		{commands::option_scale_up, "option_scale_up"},
		{commands::option_show_rotated, "option_show_rotated"},
		{commands::option_toggle_details, "option_toggle_details"},
		{commands::option_toggle_item_size, "option_toggle_item_size"},
		{commands::options, "options"},
		{commands::options_cancel, "options_cancel"},
		{commands::options_help, "options_help"},
		{commands::options_save, "options_save"},
		{commands::options_sidebar, "options_sidebar"},
		{commands::pin_item, "pin_item"},
		{commands::play, "play"},
		{commands::playback_auto_play, "playback_auto_play"},
		{commands::playback_auto_advance, "playback_auto_advance"},
		{commands::playback_last_played_pos, "playback_last_played_pos"},
		{commands::playback_menu, "playback_menu"},
		{commands::playback_other_screen_captions, "playback_other_screen_captions"},
		{commands::playback_repeat_all, "playback_repeat_all"},
		{commands::playback_repeat_none, "playback_repeat_none"},
		{commands::playback_repeat_one, "playback_repeat_one"},
		{commands::playback_seek_back, "playback_seek_back"},
		{commands::playback_seek_forward, "playback_seek_forward"},
		{commands::playback_volume_toggle, "playback_volume_toggle"},
		{commands::playback_volume0, "playback_volume0"},
		{commands::playback_volume100, "playback_volume100"},
		{commands::playback_volume200, "playback_volume200"},
		{commands::playback_volume25, "playback_volume25"},
		{commands::playback_volume50, "playback_volume50"},
		{commands::playback_volume75, "playback_volume75"},
		{commands::print, "print"},
		{commands::rate_1, "rate_1"},
		{commands::rate_2, "rate_2"},
		{commands::rate_3, "rate_3"},
		{commands::rate_4, "rate_4"},
		{commands::rate_5, "rate_5"},
		{commands::rate_none, "rate_none"},
		{commands::rate_rejected, "rate_rejected"},
		{commands::refresh, "refresh"},
		{commands::repeat_toggle, "repeat_toggle"},
		{commands::search_related, "search_related"},
		{commands::select_all, "select_all"},
		{commands::select_invert, "select_invert"},
		{commands::select_nothing, "select_nothing"},
		{commands::show_raw_preview, "show_raw_preview"},
		{commands::slideshow, "slideshow"},
		{commands::sort_date_created, "sort_date_created"},
		{commands::sort_date_original, "sort_date_original"},
		{commands::sort_date_modified, "sort_date_modified"},
		{commands::sort_dates_ascending, "sort_dates_ascending"},
		{commands::sort_dates_descending, "sort_dates_descending"},
		{commands::sort_def, "sort_def"},
		{commands::sort_name, "sort_name"},
		{commands::sort_names_ascending, "sort_names_ascending"},
		{commands::sort_names_descending, "sort_names_descending"},
		{commands::sort_size, "sort_size"},
		{commands::sort_sizes_ascending, "sort_sizes_ascending"},
		{commands::sort_sizes_descending, "sort_sizes_descending"},
		{commands::sync_analyze, "sync_analyze"},
		{commands::sync_run, "sync_run"},
		{commands::tags_run, "tags_run"},
		{commands::tags_undo, "tags_undo"},
		{commands::tool_adjust_date, "tool_adjust_date"},
		{commands::tool_burn, "tool_burn"},
		{commands::tool_convert, "tool_convert"},
		{commands::tool_copy_to_folder, "tool_copy_to_folder"},
		{commands::tool_delete, "tool_delete"},
		{commands::tool_desktop_background, "tool_desktop_background"},
		{commands::tool_edit, "tool_edit"},
		{commands::tool_edit_description, "tool_edit_description"},
		{commands::tool_edit_metadata, "tool_edit_metadata"},
		{commands::tool_eject, "tool_eject"},
		{commands::tool_file_properties, "tool_file_properties"},
		{commands::tool_import, "tool_import"},
		{commands::tool_locate, "tool_locate"},
		{commands::tool_move_to_folder, "tool_move_to_folder"},
		{commands::tool_movie, "tool_movie"},
		{commands::tool_movie_add, "tool_movie_add"},
		{commands::tool_movie_add_text, "tool_movie_add_text"},
		{commands::tool_movie_open, "tool_movie_open"},
		{commands::tool_movie_relink, "tool_movie_relink"},
		{commands::tool_movie_remove, "tool_movie_remove"},
		{commands::tool_movie_render, "tool_movie_render"},
		{commands::tool_movie_save, "tool_movie_save"},
		{commands::tool_movie_select_all, "tool_movie_select_all"},
		{commands::tool_movie_send_to_end, "tool_movie_send_to_end"},
		{commands::tool_new_folder, "tool_new_folder"},
		{commands::tool_open_with, "tool_open_with"},
		{commands::tool_refresh, "tool_refresh"},
		{commands::tool_rename, "tool_rename"},
		{commands::tool_rotate_anticlockwise, "tool_rotate_anticlockwise"},
		{commands::tool_rotate_clockwise, "tool_rotate_clockwise"},
		{commands::tool_rotate_reset, "tool_rotate_reset"},
		{commands::tool_run, "tool_run"},
		{commands::tool_save_current_video_frame, "tool_save_current_video_frame"},
		{commands::tool_scan, "tool_scan"},
		{commands::tool_share, "tool_share"},
		{commands::tool_sync, "tool_sync"},
		{commands::tool_tag, "tool_tag"},
		{commands::verbose_metadata, "verbose_metadata"},
		{commands::view_cancel, "view_cancel"},
		{commands::view_close, "view_close"},
		{commands::view_favorite_tags, "view_favorite_tags"},
		{commands::view_fullscreen, "view_fullscreen"},
		{commands::view_help, "view_help"},
		{commands::view_items, "view_items"},
		{commands::view_maximize, "view_maximize"},
		{commands::view_minimize, "view_minimize"},
		{commands::view_restore, "view_restore"},
		{commands::view_show_sidebar, "view_show_sidebar"},
		{commands::view_other_screen, "view_other_screen"},
		{commands::view_zoom, "view_zoom"},
		{commands::view_zoom_fit, "view_zoom_fit"},
		{commands::view_zoom_fit_width, "view_zoom_fit_width"},
		{commands::view_zoom_fill, "view_zoom_fill"},
		{commands::view_zoom_toggle_fit, "view_zoom_toggle_fit"},
		{commands::view_zoom_in, "view_zoom_in"},
		{commands::view_zoom_pane_flip, "view_zoom_pane_flip"},
		{commands::view_zoom_out, "view_zoom_out"},
		{commands::view_zoom_100, "view_zoom_100"},
		{commands::view_zoom_navigator_auto_hide, "view_zoom_navigator_auto_hide"},
		{commands::view_zoom_navigator_off, "view_zoom_navigator_off"},
	};
}

std::string_view command_name(const commands id)
{
	const auto found = std::ranges::find(command_names, id, &command_entry::id);
	return found == std::ranges::end(command_names) ? std::string_view{} : found->name;
}

std::optional<commands> command_from_name(const std::string_view name)
{
	const auto found = std::ranges::find(command_names, name, &command_entry::name);
	if (found == std::ranges::end(command_names)) return std::nullopt;
	return found->id;
}

const std::vector<commands>& all_commands()
{
	static const auto all = []
	{
		std::vector<commands> result;
		for (const auto& entry : command_names) result.push_back(entry.id);
		return result;
	}();
	return all;
}

#ifdef _DEBUG
void app_frame::run_test_action(const std::string_view action)
{
	if (action == "reset-graphics")
	{
		_state._events.free_graphics_resources(false, false);
		window().reset_graphics();
	}
	else if (action == "crash")
	{
		int* value = nullptr;
		*value = 19;
	}
	else if (action == "send-crash-report")
	{
#ifndef WINSTORE
		// What the start after a crash sends, sent now: a report of this run, with the fixture standing in for its
		// minidump, written to the temporary folder and removed with it once it is sent.
		const auto now = static_cast<int64_t>(core::utc_now().to_seconds()) -
		                 static_cast<int64_t>(core::date_t::offset_1970 / core::date_t::intervals_per_second);
		const auto text = df::crash_report_text();
		const auto report_text = std::format("libdesktop crash report 1\napplication: {}\nexecutable: {}\nstarted: {}\n"
		                                     "time: {}\nsignal: 0 TEST\nthread: {}\n-- text {}\n{}\n-- end\n",
		                                     core::app_name(), platform::running_app_path().str(), now - 60, now,
		                                     core::current_thread_id(), text.size(), text);

		const auto name = std::format("{}-crash-test-{}", core::app_file_stem(), now);
		const auto report_path = platform::temp_folder().combine_file(name + ".txt");
		platform::blob_save_to_file({reinterpret_cast<const uint8_t*>(report_text.data()), report_text.size()},
		                            report_path);
		platform::copy_file(known_path(platform::known_folder::test_files_folder).combine_file("Test.jpg"),
		                    report_path.extension(".dmp"), false, false);

		if (auto report = platform::read_crash_report(report_path))
		{
			// As the run's own settings say, as a real report is.
			platform::crash_report_policy policy{.run_may_report = df::run_reports_to_diffractor(),
			                                     .user_allows = setting.send_crash_dumps};
			_state.queue_async(async_queue::web, [report = std::move(*report), policy]() mutable
			{
				policy.online = platform::is_online();
				platform::send_crash_reports({report}, policy, df::crash_report_destination());
			});
		}
#endif
	}
	else if (action == "new-version")
	{
		setting.force_available_version = true;
		setting.min_show_update_day = 0;
		_state.invalidate_view(view_invalid::view_layout | view_invalid::app_layout);
	}
}
#endif

void app_frame::initialise_commands()
{
	update_command_text();

	_commands[commands::filter_photos]->text_can_change = true;
	_commands[commands::filter_videos]->text_can_change = true;
	_commands[commands::filter_audio]->text_can_change = true;
	_commands[commands::menu_group_toolbar]->text_can_change = true;
	// Labelled with what is selected, which changes with every click in the list.
	_commands[commands::menu_open_status]->text_can_change = true;
	// These toolbars are shared by several views, so their run buttons are renamed per view.
	// Without this the button keeps the text it was defined with and promises the wrong operation.
	_commands[commands::tool_run]->text_can_change = true;
	_commands[commands::edit_item_save_and_prev]->text_can_change = true;
	_commands[commands::edit_item_save_and_next]->text_can_change = true;
	// Face review names the person; Rename follows the target and Arrange follows the listing.
	_commands[commands::face_rename_person]->text_can_change = true;
	_commands[commands::face_follow_placement]->text_can_change = true;
	_commands[commands::face_confirm]->text_can_change = true;
	_commands[commands::face_reject]->text_can_change = true;

	_commands[commands::play]->icon_can_change = true;
	_commands[commands::view_fullscreen]->icon_can_change = true;
	_commands[commands::repeat_toggle]->icon_can_change = true;
	_commands[commands::playback_volume_toggle]->icon_can_change = true;
	_commands[commands::favorite]->icon_can_change = true;

	_commands[commands::option_highlight_large_items]->color = app_colors::rank_background;
	_commands[commands::rate_rejected]->color = color_rate_rejected;
	_commands[commands::label_approved]->color = color_label_approved;
	_commands[commands::label_to_do]->color = color_label_to_do;
	_commands[commands::label_select]->color = color_label_select;
	_commands[commands::label_review]->color = color_label_review;
	_commands[commands::label_second]->color = color_label_second;

	add_command_invoke(commands::tool_adjust_date, [this]
	{
		_view_batch->mode(batch_tool_mode::adjust_date);
		update_toolbar_text(commands::tool_run, std::string(_view_batch->run_text().sv()));
		_state.view_mode(view_type::batch);
	});
	add_command_invoke(commands::tool_edit_metadata, [this]
	{
		_view_batch->mode(batch_tool_mode::metadata);
		reset_selector_selection_anchor();
		update_toolbar_text(commands::tool_run, std::string(_view_batch->run_text().sv()));
		_state.view_mode(view_type::batch);
	});
	add_command_invoke(commands::tool_edit_description, [this]
	{
		// Edit metadata, opened with the keyboard in Description, which shows what the selection holds as every
		// field does.
		_view_batch->focus_description_on_opening();
		_view_batch->mode(batch_tool_mode::metadata);
		reset_selector_selection_anchor();
		update_toolbar_text(commands::tool_run, std::string(_view_batch->run_text().sv()));
		_state.view_mode(view_type::batch);
	});
	add_command_invoke(commands::exit, [this] { window().close(); });
	add_command_invoke(commands::playback_auto_play, [this] { setting.auto_play = !setting.auto_play; });
	add_command_invoke(commands::playback_auto_advance, [this] { setting.auto_advance = !setting.auto_advance; });
	add_command_invoke(commands::playback_last_played_pos,
	                   [this] { setting.last_played_pos = !setting.last_played_pos; });
	add_command_invoke(commands::playback_repeat_one, [this] { setting.repeat = repeat_mode::repeat_one; });
	add_command_invoke(commands::playback_repeat_none, [this] { setting.repeat = repeat_mode::repeat_none; });
	add_command_invoke(commands::playback_repeat_all, [this] { setting.repeat = repeat_mode::repeat_all; });
	add_command_invoke(commands::browse_back, [this] { _state.browse_back(&body()); });
	add_command_invoke(commands::browse_forward, [this] { _state.browse_forward(&body()); });

	add_command_invoke(commands::browse_next_folder, [this] { _state.open_next_path(&body(), true); });
	add_command_invoke(commands::browse_next_group,
	                   [this] { _state.select(&body(), _state.next_group_item(true), false, false, false); });
	add_command_invoke(commands::browse_next_item, [this] { _state.select_next(&body(), true, false, false); });
	add_command_invoke(commands::browse_next_item_extend, [this] { _state.select_next(&body(), true, false, true); });
	add_command_invoke(commands::browse_parent, [this] { browse_parent_invoke(_state, &body()); });
	add_command_invoke(commands::browse_previous_folder, [this] { _state.open_next_path(&body(), false); });
	add_command_invoke(commands::browse_previous_group,
	                   [this] { _state.select(&body(), _state.next_group_item(false), false, false, false); });
	add_command_invoke(commands::browse_previous_item, [this] { _state.select_next(&body(), false, false, false); });
	add_command_invoke(commands::browse_previous_item_extend,
	                   [this] { _state.select_next(&body(), false, false, true); });

	add_command_invoke(commands::tool_burn, [this] { burn_command_invoke(_state, window(), &body()); });
	add_command_invoke(commands::tool_save_current_video_frame, [this] { capture_invoke(_state, window()); });
	add_command_invoke(commands::favorite, [this] { favorite_invoke(_state, window()); });
	add_command_invoke(commands::explore, [this] { _view_explore->open(); });
	add_command_invoke(commands::explore_item, [this]
	{
		if (const auto item = _state.command_item()) _view_explore->show_item(item->path());
	});
	add_command_invoke(commands::explore_places, [this] { _view_explore->show_lens(explore_view::lens::places); });
	add_command_invoke(commands::explore_calendar, [this] { _view_explore->show_lens(explore_view::lens::calendar); });
	add_command_invoke(commands::faces, [this]
	{
		// Opened from a face on a picture, the view shows that face among its group's; from a folder's menu, Unknown
		// limited to that folder (docs/faces.md#96-a-folders-faces); from a person's years, the person's page.
		if (const auto face = std::exchange(_state._pending_face, std::nullopt)) _view_faces->open_at_face(*face);
		else if (const auto folder = std::exchange(_state._pending_faces_folder, std::nullopt))
			_view_faces->review_folder(*folder);
		else if (const auto person = std::exchange(_state._pending_faces_person, std::nullopt))
			_view_faces->open(*person);
		else _view_faces->open();
	});
	add_command_invoke(commands::face_rename_person, [this] { _view_faces->rename(); });
	add_command_invoke(commands::face_follow_placement, [this] { _view_faces->follow_placement(); });
	add_command_invoke(commands::face_undo_placement, [this] { _view_faces->undo_placement(); });
	add_command_invoke(commands::face_hide, [this] { _view_faces->hide(true); });
	add_command_invoke(commands::face_not_a_face, [this] { _view_faces->mark_not_a_face(); });
	add_command_invoke(commands::face_show_again, [this] { _view_faces->hide(false); });
	add_command_invoke(commands::face_delete, [this] { _view_faces->delete_pictures(); });
	add_command_invoke(commands::face_reject, [this] { _view_faces->reject(); });
	add_command_invoke(commands::face_name, [this] { _view_faces->name_faces(); });
	add_command_invoke(commands::face_name_picture, [this]
	{
		// docs/faces.md#93-faces-on-a-picture: the one face on the picture the commands act on, named in the popup
		// docs/faces.md#95-naming-a-face describes, then on to the next picture where the user asked to be.
		const auto item = _state.command_item();
		const auto target = item ? only_face_on_picture(_state, item->path()) : picture_face_target{};
		if (!target.face) return;
		const auto named = name_picture_face(_state, window(), *target.face, picture_naming::anyone, true);
		if (named.named) _state.invalidate_view(view_invalid::view_redraw | view_invalid::command_state);
		if (named.next) _state.select_next(&body(), true, false, false);
	});
	add_command_invoke(commands::face_confirm, [this] { _view_faces->confirm(); });
	add_command_invoke(commands::face_search, [this] { _view_faces->search_face(); });
	add_command_invoke(commands::face_person_search, [this] { _view_faces->search_person(); });
	// docs/design.md#explore: Explore scoped to the named person whose page Faces shows.
	add_command_invoke(commands::face_person_years, [this]
	{
		if (const auto person = _view_faces->years_person(); !person.empty()) _view_explore->open_person(person);
	});
	add_command_invoke(commands::face_open_in_folder, [this] { _view_faces->open_in_folder(); });
	add_command_invoke(commands::face_save_names, [this] { _view_faces->save_names(); });
	add_command_invoke(commands::face_export, [this] { _view_faces->export_data(); });
	add_command_invoke(commands::face_import, [this] { _view_faces->import_data(); });

	add_command_invoke(commands::view_minimize, [this] { window().sys_command(platform::sys_command_type::minimize); });
	add_command_invoke(commands::view_maximize, [this] { window().sys_command(platform::sys_command_type::maximize); });
	add_command_invoke(commands::view_restore, [this] { window().sys_command(platform::sys_command_type::restore); });
	// Either one is, to Windows, the window's maximize button. The platform decides when it offers snap layouts on it.
	find_or_create_command_info(commands::view_maximize)->caption = ui::caption_glyph::maximize;
	find_or_create_command_info(commands::view_restore)->caption = ui::caption_glyph::restore;
	add_command_invoke(commands::view_close, [this] { _view->exit(); });
	add_command_invoke(commands::edit_item_save, [this]
	{
		if (_state.view_mode() == view_type::locate) _view_locate->run();
		else _view_edit->save_current();
	});
	add_command_invoke(commands::edit_item_save_and_prev, [this]
	{
		if (_state.view_mode() == view_type::locate) _view_locate->run_and_next(false);
		else _view_edit->save_and_next(false);
	});
	add_command_invoke(commands::edit_item_save_and_next, [this]
	{
		if (_state.view_mode() == view_type::locate) _view_locate->run_and_next(true);
		else _view_edit->save_and_next(true);
	});
	add_command_invoke(commands::edit_item_save_as, [this] { _view_edit->save_as(); });
	add_command_invoke(commands::edit_item_color_reset, [this] { _view_edit->color_reset(); });
	add_command_invoke(commands::tool_rotate_reset, [this] { _view_edit->rotate_reset(); });
	add_command_invoke(commands::edit_item_auto_color, [this] { _view_edit->auto_color(); });
	add_command_invoke(commands::edit_item_auto_document, [this] { _view_edit->auto_document(); });
	add_command_invoke(commands::edit_item_auto_straighten, [this] { _view_edit->auto_straighten(); });
	add_command_invoke(commands::edit_item_preview, [this] { _view_edit->toggle_preview(); });
	add_command_invoke(commands::tool_convert, [this]
	{
		_view_batch->mode(batch_tool_mode::convert);
		update_toolbar_text(commands::tool_run, std::string(_view_batch->run_text().sv()));
		_state.view_mode(view_type::batch);
	});
	add_command_invoke(commands::tool_copy_to_folder, [this] { copy_move_invoke(_state, window(), body(), false); });
	add_command_invoke(commands::tool_delete, [this] { delete_items(_state.selected_items()); });
	add_command_invoke(commands::tool_desktop_background, [this] { desktop_background_invoke(_state, window()); });
	add_command_invoke(commands::tool_edit, [this] { edit_invoke(_state); });
	add_command_invoke(commands::tool_movie, [this] { _state.view_mode(view_type::movie); });
	add_command_invoke(commands::tool_movie_add, [this] { _view_movie->add_files(); });
	add_command_invoke(commands::tool_movie_remove, [this] { _view_movie->remove_current(); });
	add_command_invoke(commands::tool_movie_send_to_end, [this] { _view_movie->send_selection_to_end(); });
	add_command_invoke(commands::tool_movie_select_all, [this] { _view_movie->select_all(); });
	add_command_invoke(commands::tool_movie_open, [this] { _view_movie->open_project(); });
	add_command_invoke(commands::tool_movie_save, [this] { _view_movie->save_project(); });
	add_command_invoke(commands::tool_movie_add_text, [this] { _view_movie->add_text_screen(); });
	add_command_invoke(commands::tool_movie_relink, [this] { _view_movie->relink_missing(); });
	add_command_invoke(commands::tool_movie_render, [this] { _view_movie->render_movie(); });
	add_command_invoke(commands::edit_copy, [this]
	{
		if (!copy_document_selection(_state) && !copy_text_selection(_state))
			cut_copy_invoke(_state, window(), &body(), false);
	});
	add_command_invoke(commands::edit_copy_item_path, [this] { copy_item_path_invoke(_state); });
	add_command_invoke(commands::edit_cut, [this]
	{
		const auto document = document_with_keyboard(_state);
		const auto texts = texts_with_keyboard(_state);
		if ((!document || !document->has_selection()) && (!texts || !texts->has_selection()))
			cut_copy_invoke(_state, window(), &body(), true);
	});
	add_command_invoke(commands::edit_paste, [this] { edit_paste_invoke(_state, window(), body()); });
	add_command_invoke(commands::tool_eject, [this]
	{ eject_invoke(_state, window(), [this] { invalidate_view(view_invalid::sidebar_drives); }); });
	add_command_invoke(commands::tool_file_properties, [this] { file_properties_invoke(_state, window(), &body()); });
	add_command_invoke(commands::browse_search, [this] { _search_edit->focus(); });
	add_command_invoke(commands::filter_items, [this] { focus_filter_edit(); });
	add_command_invoke(commands::select_all, [this]
	{
		if (const auto document = document_with_keyboard(_state))
		{
			document->select_all(_state.display_state()->_selected_item_data);
			invalidate_view(view_invalid::view_redraw);
		}
		else if (const auto texts = texts_with_keyboard(_state))
		{
			texts->select_all();
			invalidate_view(view_invalid::view_redraw);
		}
		else if (_state.view_mode() == view_type::faces)
		{
			_view_faces->select_all();
		}
		else
		{
			_state.select_all(&body());
		}
	});
	add_command_invoke(commands::browse_recursive, [this] { show_flatten_invoke(_state, window(), &body()); });
	add_command_invoke(commands::view_fullscreen, [this] { toggle_full_screen(); });
	add_command_invoke(commands::option_highlight_large_items, [this]
	{ setting_invoke(_state, setting.highlight_large_items, !setting.highlight_large_items); });
	// A toggle, not a set: this is the one the menu shows, so clicking it while it is ticked has to
	// do something. Ascending stays an explicit set because the empty-results surface offers
	// whichever direction is not current by name.
	add_command_invoke(commands::sort_dates_descending, [this]
	{ setting_invoke(_state, setting.sort_dates_descending, !setting.sort_dates_descending); });
	add_command_invoke(commands::sort_dates_ascending,
	                   [this] { setting_invoke(_state, setting.sort_dates_descending, false); });
	// Name and size remember their own directions, each the toggle its menu entry shows and the set the end of the
	// listing offers by name, as dates do.
	add_command_invoke(commands::sort_names_descending, [this]
	{ setting_invoke(_state, setting.sort_names_descending, !setting.sort_names_descending); });
	add_command_invoke(commands::sort_names_ascending,
	                   [this] { setting_invoke(_state, setting.sort_names_descending, false); });
	add_command_invoke(commands::sort_sizes_ascending,
	                   [this] { setting_invoke(_state, setting.sort_sizes_ascending, !setting.sort_sizes_ascending); });
	add_command_invoke(commands::sort_sizes_descending,
	                   [this] { setting_invoke(_state, setting.sort_sizes_ascending, false); });
	add_command_invoke(commands::options, [this] { _view_options->open(options_section::top); });
	add_command_invoke(commands::options_save, [this] { _view_options->save(); });
	add_command_invoke(commands::options_cancel, [this] { _view_options->cancel(); });
	add_command_invoke(commands::options_help, [] { options_view::help(); });
	add_command_invoke(commands::keyboard,
	                   [this] { show_keyboard_reference(_state, window(), _commands, _command_groups); });
	add_command_invoke(commands::tool_locate, [this]
	{
		if (can_process_selection_or_explain(_state, &body(), window(), tt.command_locate,
		                                     df::process_items_type::can_save_metadata))
		{
			_state.view_mode(view_type::locate);
		}
	});
	add_command_invoke(commands::tool_move_to_folder, [this] { copy_move_invoke(_state, window(), body(), true); });
	add_command_invoke(commands::view_show_sidebar,
	                   [this] { setting_invoke(_state, setting.show_sidebar, !setting.show_sidebar); });
	add_command_invoke(commands::view_other_screen, [this]
	{
		setting.show_other_screen = !setting.show_other_screen;
		update_other_screen();
		invalidate_view(view_invalid::command_state | view_invalid::options_save);
	});
	add_command_invoke(commands::tool_new_folder, [this] { new_folder_invoke(_state, window(), &body()); });
#ifndef DIFFRACTOR_PACKAGE_UPDATES
	add_command_invoke(commands::info_new_version, [this] { show_update_dialog(_state, window()); });
	add_command_invoke(commands::info_check_for_updates, [this] { show_update_dialog(_state, window()); });
#endif
	add_command_invoke(commands::browse_open_containingfolder,
	                   [this] { containing_folder_invoke(_state, window(), &body()); });
	add_command_invoke(commands::browse_open_googlemap, [this] { _state.open_gps_on_google_maps(); });
	add_command_invoke(commands::browse_open_in_file_browser,
	                   [this] { open_in_file_browser_invoke(_state, window(), &body()); });
	add_command_invoke(commands::tool_open_with, [this] { open_with_invoke(_state, window(), &body(), _commands); });
	add_command_invoke(commands::pin_item, [this] { pin_invoke(_state); });
	add_command_invoke(commands::play, [this] { _state.play(&body()); });
	add_command_invoke(commands::playback_seek_back, [this] { _state.seek_steps(-1); });
	add_command_invoke(commands::playback_seek_forward, [this] { _state.seek_steps(1); });
	add_command_invoke(commands::playback_other_screen_captions, [this]
	{
		setting.other_screen_captions = !setting.other_screen_captions;
		invalidate_view(view_invalid::media_elements | view_invalid::command_state | view_invalid::options_save);
	});
	add_command_invoke(commands::slideshow, [this] { _state.toggle_slideshow(&body()); });
	add_command_invoke(commands::print, [this] { print_invoke(_state, window(), &body()); });
	add_command_invoke(commands::rate_none, [this] { rate_items_invoke(_state, window(), &body(), 0); });
	add_command_invoke(commands::rate_1, [this] { rate_items_invoke(_state, window(), &body(), 1); });
	add_command_invoke(commands::rate_2, [this] { rate_items_invoke(_state, window(), &body(), 2); });
	add_command_invoke(commands::rate_3, [this] { rate_items_invoke(_state, window(), &body(), 3); });
	add_command_invoke(commands::rate_4, [this] { rate_items_invoke(_state, window(), &body(), 4); });
	add_command_invoke(commands::rate_5, [this] { rate_items_invoke(_state, window(), &body(), 5); });
	add_command_invoke(commands::rate_rejected, [this]
	{
		const auto& items = _state.selected_items().items();
		const auto all_rejected = !items.empty() && std::ranges::all_of(items, [](const df::item_element_ptr& item)
		{ return item->rating() == -1; });
		rate_items_invoke(_state, window(), &body(), all_rejected ? 0 : -1);
	});
	add_command_invoke(commands::label_select,
	                   [this] { label_items_invoke(_state, window(), &body(), label_select_text); });
	add_command_invoke(commands::label_second,
	                   [this] { label_items_invoke(_state, window(), &body(), label_second_text); });
	add_command_invoke(commands::label_approved,
	                   [this] { label_items_invoke(_state, window(), &body(), label_approved_text); });
	add_command_invoke(commands::label_review,
	                   [this] { label_items_invoke(_state, window(), &body(), label_review_text); });
	add_command_invoke(commands::label_to_do,
	                   [this] { label_items_invoke(_state, window(), &body(), label_to_do_text); });
	add_command_invoke(commands::label_none, [this] { label_items_invoke(_state, window(), &body(), {}); });
	add_command_invoke(commands::refresh, [this] { reload(); });
	add_command_invoke(commands::favorite_tags, [this] { favorite_tags_invoke(_state, window()); });
	add_command_invoke(commands::search_related, [this] { related_invoke(_state, window(), &body()); });
	add_command_invoke(commands::tool_rename, [this] { rename_invoke(_state, window(), &body()); });
	add_command_invoke(commands::repeat_toggle, [this] { repeat_mode_toggle(_state, window()); });
	add_command_invoke(commands::tool_rotate_anticlockwise,
	                   [this] { rotate_invoke(_state, window(), &body(), core::simple_transform::rot_270); });
	add_command_invoke(commands::tool_rotate_clockwise,
	                   [this] { rotate_invoke(_state, window(), &body(), core::simple_transform::rot_90); });
	add_command_invoke(commands::option_scale_up,
	                   [this] { setting_invoke(_state, setting.scale_up, !setting.scale_up); });
	add_command_invoke(commands::view_favorite_tags, [this]
	{
		setting.sidebar.show_favorite_tags_only = !setting.sidebar.show_favorite_tags_only;
		_state.invalidate_view(view_invalid::sidebar);
	});
	add_command_invoke(commands::tool_scan, [this] { scan_invoke(_state, window(), &body()); });
	add_command_invoke(commands::options_sidebar, [this] { _view_options->open(options_section::sidebar); });
	add_command_invoke(commands::select_invert, [this] { _state.select_inverse(&body()); });
	add_command_invoke(commands::select_nothing, [this] { _state.select_nothing(&body()); });
	add_command_invoke(commands::tool_share, [this] { share_invoke(_state, window(), &body()); });
	add_command_invoke(commands::option_show_rotated,
	                   [this] { setting_invoke(_state, setting.show_rotated, !setting.show_rotated); });
	add_command_invoke(commands::verbose_metadata, [this]
	{
		setting_invoke(_state, setting.verbose_metadata, !setting.verbose_metadata);
		invalidate_view(view_invalid::media_elements);
	});
	add_command_invoke(commands::show_raw_preview, [this]
	{
		setting_invoke(_state, setting.raw_preview, !setting.raw_preview);
		invalidate_view(view_invalid::media_elements);
	});
	add_command_invoke(commands::tool_tag, [this] { _state.view_mode(view_type::tags); });
	add_command_invoke(commands::option_toggle_details,
	                   [this] { toggle_details_invoke(_state, platform::current_key_state().shift); });
	add_command_invoke(commands::option_toggle_item_size, [this]
	{
		toggle_layout_scale_invoke(_state, window());
		invalidate_view(view_invalid::view_layout);
	});
	add_command_invoke(commands::view_help, [this] { about_invoke(_state, window(), _commands, _command_groups); });
	add_command_invoke(commands::view_items, [this] { _view->exit(); });
	add_command_invoke(commands::large_font, [this] { font_invoke(_state, window()); });
	add_command_invoke(commands::playback_volume_toggle, [this] { toggle_volume(); });
	add_command_invoke(commands::playback_volume200, [this] { setting.media_volume = media_volume_boost; });
	add_command_invoke(commands::playback_volume100, [this] { setting.media_volume = media_volumes[0]; });
	add_command_invoke(commands::playback_volume75, [this] { setting.media_volume = media_volumes[1]; });
	add_command_invoke(commands::playback_volume50, [this] { setting.media_volume = media_volumes[2]; });
	add_command_invoke(commands::playback_volume25, [this] { setting.media_volume = media_volumes[3]; });
	add_command_invoke(commands::playback_volume0, [this] { setting.media_volume = media_volumes[4]; });
	add_command_invoke(commands::view_zoom, [this] { zoom_invoke(_state, window()); });
	add_command_invoke(commands::view_zoom_fit, [this] { zoom_fit_invoke(_state); });
	add_command_invoke(commands::view_zoom_fit_width,
	                   [this] { zoom_fit_variant_invoke(_state, df::zoom_scale_mode::fit_width); });
	add_command_invoke(commands::view_zoom_fill,
	                   [this] { zoom_fit_variant_invoke(_state, df::zoom_scale_mode::fill); });
	add_command_invoke(commands::view_zoom_toggle_fit, [this] { zoom_toggle_fit_invoke(_state); });
	add_command_invoke(commands::view_zoom_100, [this] { zoom_100_invoke(_state); });
	add_command_invoke(commands::view_zoom_in, [this]
	{
		if (_state.view_mode() == view_type::explore) _view_explore->step_globe_zoom(1);
		else zoom_step_invoke(_state, 1);
	});
	add_command_invoke(commands::view_zoom_pane_flip, [this]
	{
		if (const auto display = _state.display_state()) display->flip_zoom_pane();
	});
	add_command_invoke(commands::view_zoom_out, [this]
	{
		if (_state.view_mode() == view_type::explore) _view_explore->step_globe_zoom(-1);
		else zoom_step_invoke(_state, -1);
	});
	add_command_invoke(commands::view_zoom_navigator_auto_hide,
	                   [this] { zoom_navigator_mode_invoke(_state, zoom_navigator_mode::auto_hide); });
	add_command_invoke(commands::view_zoom_navigator_off,
	                   [this] { zoom_navigator_mode_invoke(_state, zoom_navigator_mode::off); });

	add_command_invoke(commands::filter_photos, [this]
	{
		_state.filter().toggle(file_group::photo);
		invalidate_view(view_invalid::command_state | view_invalid::group_layout);
	});
	add_command_invoke(commands::filter_videos, [this]
	{
		_state.filter().toggle(file_group::video);
		invalidate_view(view_invalid::command_state | view_invalid::group_layout);
	});
	add_command_invoke(commands::filter_audio, [this]
	{
		_state.filter().toggle(file_group::audio);
		invalidate_view(view_invalid::command_state | view_invalid::group_layout);
	});

	add_command_invoke(commands::group_album, [this] { _state.group_order(group_by::album_show, {}); });
	add_command_invoke(commands::group_year, [this] { _state.group_order(group_by::year, {}); });
	add_command_invoke(commands::group_artist, [this] { _state.group_order(group_by::artist, {}); });
	add_command_invoke(commands::group_genre, [this] { _state.group_order(group_by::genre, {}); });
	add_command_invoke(commands::group_aspect_ratio, [this] { _state.group_order(group_by::aspect_ratio, {}); });
	add_command_invoke(commands::group_camera, [this] { _state.group_order(group_by::camera, {}); });
	add_command_invoke(commands::group_created, [this] { _state.group_order(group_by::date_created, {}); });
	add_command_invoke(commands::group_original, [this] { _state.group_order(group_by::date_original, {}); });
	add_command_invoke(commands::group_presence, [this] { _state.group_order(group_by::presence, {}); });
	add_command_invoke(commands::group_file_type, [this] { _state.group_order(group_by::file_type, {}); });
	add_command_invoke(commands::group_location, [this] { _state.group_order(group_by::location, {}); });
	add_command_invoke(commands::group_modified, [this] { _state.group_order(group_by::date_modified, {}); });
	add_command_invoke(commands::group_pixels, [this] { _state.group_order(group_by::resolution, {}); });
	add_command_invoke(commands::group_rating, [this] { _state.group_order(group_by::rating_label, {}); });
	add_command_invoke(commands::group_shuffle, [this] { _state.group_order(group_by::shuffle, {}); });
	add_command_invoke(commands::group_size, [this] { _state.group_order(group_by::size, {}); });
	add_command_invoke(commands::group_extension, [this] { _state.group_order(group_by::extension, {}); });
	add_command_invoke(commands::group_folder, [this] { _state.group_order(group_by::folder, {}); });
	add_command_invoke(commands::group_toggle, [this] { _state.toggle_group_order(); });

	add_command_invoke(commands::sort_def, [this] { _state.group_order({}, sort_by::def); });
	add_command_invoke(commands::sort_name, [this] { _state.group_order({}, sort_by::name); });
	add_command_invoke(commands::sort_size, [this] { _state.group_order({}, sort_by::size); });
	add_command_invoke(commands::sort_date_created, [this] { _state.group_order({}, sort_by::date_created); });
	add_command_invoke(commands::sort_date_original, [this] { _state.group_order({}, sort_by::date_original); });
	add_command_invoke(commands::sort_date_modified, [this] { _state.group_order({}, sort_by::date_modified); });

	add_command_invoke(commands::tool_import, [this] { _state.view_mode(view_type::import); });
	add_command_invoke(commands::tool_sync, [this] { _state.view_mode(view_type::sync); });

	add_command_invoke(commands::tool_run, [this]
	{
		if (_state.view_mode() == view_type::batch) _view_batch->run();
		else _view_rename->run();
	});

	add_command_invoke(commands::tool_refresh, [this]
	{
		if (_state.view_mode() == view_type::batch && _view_batch) _view_batch->refresh();
	});

	add_command_invoke(commands::import_analyze, [this] { _view_import->analyze(); });
	add_command_invoke(commands::import_run, [this] { _view_import->run(); });

	add_command_invoke(commands::locate_run, [this] { _view_locate->run(); });
	add_command_invoke(commands::locate_undo, [this] { _view_locate->undo_nearby(); });

	add_command_invoke(commands::sync_analyze, [this] { _view_sync->analyze(); });
	add_command_invoke(commands::sync_run, [this] { _view_sync->run(); });

	add_command_invoke(commands::tags_run, [this]
	{
		if (_view == _view_tag_review.get()) _view_tag_review->run();
		else _view_tags->run();
	});
	add_command_invoke(commands::tags_undo, [this] { _view_tag_review->undo(); });

	// Cancel stops the running task and leaves the view open; Close always exits the view.
	add_command_invoke(commands::view_cancel, [this]
	{
		if (_view) _view->cancel_operation();
	});

	add_command_invoke(commands::english, [this] { select_language("en"); });

	// Rebuilt by each layout of the status bar, so it lists exactly what the bar had no room for then.
	_commands[commands::menu_bar_more]->menu = [this]
	{
		return _bar_overflow;
	};

	// Chrome's menu: what is looked at first, the menus by subject, the tools, then Cut, Copy and Paste as one row of
	// buttons, and help and Exit last.
	_commands[commands::menu_main]->menu = [this]
	{
		const auto edit = std::make_shared<ui::command>();
		edit->buttons = {find_command(commands::edit_cut), find_command(commands::edit_copy),
		                 find_command(commands::edit_paste)};
		std::vector<ui::command_ptr> result = {find_command(commands::view_fullscreen),
		                                       find_command(commands::view_other_screen),
		                                       find_command(commands::play),
		                                       find_command(commands::slideshow),
		                                       find_command(commands::browse_search),
		                                       nullptr,
		                                       find_command(commands::menu_navigate),
		                                       find_command(commands::menu_open),
		                                       find_command(commands::menu_tools),
		                                       find_command(commands::menu_rate_or_label),
		                                       find_command(commands::menu_select),
		                                       find_command(commands::menu_group),
		                                       find_command(commands::menu_options),
		                                       nullptr,
		                                       find_command(commands::tool_import),
		                                       find_command(commands::tool_sync),
		                                       find_command(commands::tool_scan),
		                                       find_command(commands::refresh),
		                                       find_command(commands::tool_new_folder),
		                                       find_command(commands::favorite),
		                                       nullptr,
		                                       edit,
		                                       nullptr,
		                                       find_command(commands::keyboard),
		                                       find_command(commands::view_help),
#ifndef DIFFRACTOR_PACKAGE_UPDATES
		                                       find_command(commands::info_check_for_updates),
#endif
		                                       find_command(commands::exit)};
		return result;
	};
	_commands[commands::menu_options]->menu = [this]
	{
		std::vector<ui::command_ptr> result = {
			find_command(commands::options),
			find_command(commands::favorite_tags),
			nullptr,
			find_command(commands::menu_display_options),
			find_command(commands::playback_menu),
			find_command(commands::menu_language),
		};
		return result;
	};
	_commands[commands::menu_open]->menu = [this]
	{
		std::vector<ui::command_ptr> result;
		auto selected_items = std::make_shared<df::item_set>(_state.selected_items());

		if (selected_items->single_file_extension())
		{
			const auto first_item = selected_items->items().front();
			const auto ext = first_item->extension();
			const auto handlers = platform::assoc_handlers(ext);

			for (const auto& h : handlers)
			{
				auto command = std::make_shared<ui::command>();
				command->text = str_format(tt.open_with_fmt.sv(), h.name);
				command->invoke = _scope.guard([this, h, selected_items]
				{
					const auto success = h.invoke(selected_items->file_paths(), selected_items->folder_paths());

					if (!success)
					{
						const auto dlg = make_dlg(window());
						dlg->show_message(icon_index::error, tt.open_with_title, tt.open_with_failed);
					}
				});

				result.emplace_back(command);
			}

			const auto tool_target = selected_external_tool_target(*selected_items);
			const auto file_tools = tool_target.is_empty() ? std::vector<std::shared_ptr<file_tool>>{}
			                                               : first_item->file_type()->all_tools();

			if (!file_tools.empty())
			{
				std::vector<ui::command_ptr> file_tool_commands;

				for (const auto& t : file_tools)
				{
					if (t->exists())
					{
						auto command = std::make_shared<ui::command>();
						command->text = str_format(tt.open_with_fmt.sv(), t->text);
						command->invoke = _scope.guard([this, t, tool_target]
						{
							const auto success = t->invoke(tool_target);

							if (!success)
							{
								const auto dlg = make_dlg(window());
								dlg->show_message(icon_index::error, tt.open_with_title, tt.open_with_failed);
							}
						});

						file_tool_commands.emplace_back(command);
					}
				}

				if (!result.empty() && !file_tool_commands.empty())
				{
					result.emplace_back(nullptr);
				}

				result.insert(result.end(), file_tool_commands.begin(), file_tool_commands.end());
			}

			if (!result.empty())
			{
				result.emplace_back(nullptr);
			}
		}

		result.emplace_back(find_command(commands::tool_open_with));
		result.emplace_back(find_command(commands::browse_open_containingfolder));
		result.emplace_back(nullptr);

		if (_state.has_gps())
		{
			for (const auto& link : all_map_links())
			{
				auto command = std::make_shared<ui::command>();
				command->icon = icon_index::location;
				command->text = str_format(tt.open_with_fmt.sv(), link.text);
				command->invoke = [link, this]
				{
					_state.open_gps_on_map(link.url);
				};
				result.emplace_back(command);
			}
		}
		else
		{
			result.emplace_back(find_command(commands::browse_open_googlemap));
		}

		result.emplace_back(nullptr);
		result.emplace_back(find_command(commands::browse_open_in_file_browser));
		result.emplace_back(find_command(commands::tool_file_properties));
		return result;
	};
	_commands[commands::menu_open_status]->menu = _commands[commands::menu_open]->menu;
	// Newest first, each named by what it did and how many items it changed.
	_commands[commands::menu_recent_changes]->menu = [this]
	{
		std::vector<ui::command_ptr> result;

		for (const auto& change : _state.session_changes())
		{
			auto command = std::make_shared<ui::command>();
			command->icon = change.icon;
			command->text = std::format("{} \u00B7 {}", change.what,
			                            format_plural_text(tt.title_item_count_fmt,
			                                               static_cast<int64_t>(change.paths.size())));
			command->invoke = [this, paths = change.paths]
			{
				_state.open_changed(&body(), paths);
			};
			result.emplace_back(command);
		}

		// docs/design.md#undoing-a-bulk-change: the last bulk change, opened again with Undo ready, until another
		// replaces it.
		if (const auto& change = _state.last_bulk_change())
		{
			auto command = std::make_shared<ui::command>();
			command->icon = icon_index::undo;
			command->text = std::format("{}: {}", tt.platform_text.menu_undo, change->what);
			command->invoke = [this]
			{
				open_bulk_change();
			};
			result.emplace_back(nullptr);
			result.emplace_back(command);
		}

		return result;
	};
	_commands[commands::menu_language]->menu = [this]
	{
		const auto lang_folder = known_path(platform::known_folder::running_app_folder).combine("languages");
		const auto folder_contents = platform::iterate_file_items(lang_folder, false);

		std::vector<ui::command_ptr> result;
		result.emplace_back(find_command(commands::english));
		result.emplace_back(nullptr);

		std::vector<std::string> lang_codes;
		for (const auto& f : folder_contents.files)
		{
			const auto lang_path = lang_folder.combine_file(f.name);
			if (core::icmp(lang_path.extension(), ".po") == 0)
			{
				lang_codes.emplace_back(lang_path.file_name_without_extension());
			}
		}
		std::ranges::sort(lang_codes);

		for (const auto& lang_code : lang_codes)
		{
			auto command = std::make_shared<ui::command>();
			command->text = language_name(lang_code);
			command->checked = setting.language == lang_code;
			command->invoke = [this, lang_code]
			{
				select_language(lang_code);
			};

			result.emplace_back(command);
		}
		return result;
	};
	// One definition of what a tool is. The panel affordance adds the file operations it also
	// carries, because the context menus already list those at their own top level.
	const auto tools_menu = [this]
	{
		std::vector<ui::command_ptr> result = {
			find_command(commands::tool_edit),
			find_command(commands::tool_movie),
			find_command(commands::tool_tag),
			find_command(commands::tool_locate),
			find_command(commands::tool_adjust_date),
			find_command(commands::tool_edit_metadata),
			nullptr,
			find_command(commands::tool_rotate_anticlockwise),
			find_command(commands::tool_rotate_clockwise),
			find_command(commands::tool_convert),
			find_command(commands::tool_save_current_video_frame),
			nullptr,
			find_command(commands::search_related),
			find_command(commands::tool_desktop_background),
			find_command(commands::tool_share),
			find_command(commands::tool_burn),
			find_command(commands::print),
		};
		return result;
	};
	_commands[commands::menu_tools]->menu = tools_menu;
	_commands[commands::menu_tools_toolbar]->menu = [this, tools_menu]
	{
		auto result = tools_menu();
		result.emplace_back(nullptr);
		result.emplace_back(find_command(commands::tool_delete));
		result.emplace_back(find_command(commands::tool_rename));
		result.emplace_back(find_command(commands::tool_copy_to_folder));
		result.emplace_back(find_command(commands::tool_move_to_folder));
		return result;
	};
	// The toolbar button and the menu entry open the same list; they only differ in their label.
	const auto group_menu = [this]
	{
		std::vector<ui::command_ptr> result = {
			find_command(commands::group_album),
			find_command(commands::group_year),
			find_command(commands::group_artist),
			find_command(commands::group_genre),
			find_command(commands::group_aspect_ratio),
			find_command(commands::group_camera),
			find_command(commands::group_created),
			find_command(commands::group_original),
			find_command(commands::group_modified),
			find_command(commands::group_extension),
			find_command(commands::group_file_type),
			find_command(commands::group_location),
			find_command(commands::group_pixels),
			find_command(commands::group_presence),
			find_command(commands::group_rating),
			find_command(commands::group_size),
			find_command(commands::group_folder),
			nullptr,
			find_command(commands::sort_def),
			find_command(commands::sort_name),
			find_command(commands::sort_size),
			find_command(commands::sort_date_created),
			find_command(commands::sort_date_original),
			find_command(commands::sort_date_modified),
			nullptr,
			// A direction, not a sort key, so it sits outside the Sort by group. One item rather than the
			// ascending/descending pair it was: of those two the tick was permanently on one, and clicking
			// the ticked one set the value it already had. Names and sizes each have theirs.
			find_command(commands::sort_dates_descending),
			find_command(commands::sort_names_descending),
			find_command(commands::sort_sizes_ascending),
			find_command(commands::group_shuffle),
			find_command(commands::group_toggle),
		};
		return result;
	};
	_commands[commands::menu_group]->menu = group_menu;
	_commands[commands::menu_group_toolbar]->menu = group_menu;
	// docs/faces.md#92-faces: how the Faces view lists the faces of the groups selected.
	_commands[commands::menu_select]->menu = [this]
	{
		std::vector<ui::command_ptr> result = {
			find_command(commands::browse_previous_item),
			find_command(commands::browse_previous_item_extend),
			find_command(commands::browse_next_item),
			find_command(commands::browse_next_item_extend),
			nullptr,
			find_command(commands::select_all),
			find_command(commands::select_invert),
			find_command(commands::select_nothing),
			nullptr,
			find_command(commands::pin_item),
		};
		return result;
	};

	_commands[commands::menu_rate_or_label]->menu = [this]
	{
		std::vector<ui::command_ptr> result = {
			find_command(commands::rate_1),
			find_command(commands::rate_2),
			find_command(commands::rate_3),
			find_command(commands::rate_4),
			find_command(commands::rate_5),
			nullptr,
			find_command(commands::rate_none),
			find_command(commands::rate_rejected),
			nullptr,
			find_command(commands::label_select),
			find_command(commands::label_second),
			find_command(commands::label_approved),
			find_command(commands::label_review),
			find_command(commands::label_to_do),
			find_command(commands::label_none),
		};

		return result;
	};
	_commands[commands::menu_navigate]->menu = [this]
	{
		std::vector<ui::command_ptr> result = {
			find_command(commands::browse_parent),
			find_command(commands::browse_back),
			find_command(commands::browse_forward),
			find_command(commands::browse_previous_folder),
			find_command(commands::browse_next_folder),
			find_command(commands::browse_previous_group),
			find_command(commands::browse_next_group),
			nullptr,
			find_command(commands::browse_recursive),
			nullptr,
			find_command(commands::explore),
			find_command(commands::faces),
			find_command(commands::menu_recent_changes),
		};
		return result;
	};
	_commands[commands::menu_display_options]->menu = [this]
	{
		std::vector<ui::command_ptr> result = {
			find_command(commands::option_scale_up),
			find_command(commands::option_show_rotated),
			find_command(commands::option_highlight_large_items),
			find_command(commands::verbose_metadata),
			find_command(commands::show_raw_preview),
			nullptr,
			find_command(commands::large_font),
			nullptr,
			find_command(commands::view_show_sidebar),
			find_command(commands::option_toggle_item_size),
			find_command(commands::option_toggle_details),
		};

		return result;
	};
	_commands[commands::menu_zoom]->menu = [this]
	{
		std::vector<ui::command_ptr> result{find_command(commands::view_zoom),
		                                    nullptr,
		                                    find_command(commands::view_zoom_fit),
		                                    find_command(commands::view_zoom_fit_width),
		                                    find_command(commands::view_zoom_fill),
		                                    find_command(commands::view_zoom_100),
		                                    find_command(commands::view_zoom_in),
		                                    find_command(commands::view_zoom_out),
		                                    nullptr};
		const auto display = _state.display_state();
		const auto current_scale = display ? display->zoom_scale_percent() : 0;
		for (const auto scale : df::zoom_view_state::ladder())
		{
			auto command = std::make_shared<ui::command>();
			command->text = std::format("{}%", core::round(scale * 100.0));
			command->checked = current_scale == core::round(scale * 100.0);
			command->enable = display && display->can_zoom();
			command->invoke = [display, scale]
			{
				if (display) display->zoom_scale(scale);
			};
			result.emplace_back(std::move(command));
		}
		if (display && display->is_comparison())
		{
			result.emplace_back(nullptr);
			result.emplace_back(find_command(commands::view_zoom_pane_flip));
		}
		result.emplace_back(nullptr);
		result.emplace_back(find_command(commands::menu_zoom_navigator));
		return result;
	};
	_commands[commands::menu_zoom_navigator]->menu = [this]
	{
		std::vector<ui::command_ptr> result{find_command(commands::view_zoom_navigator_auto_hide),
		                                    find_command(commands::view_zoom_navigator_off)};
		return result;
	};
	_commands[commands::menu_playback]->menu = _commands[commands::playback_menu]->menu = [this]
	{
		std::vector<ui::command_ptr> result = {
			find_command(commands::playback_volume200),
			find_command(commands::playback_volume100),
			find_command(commands::playback_volume75),
			find_command(commands::playback_volume50),
			find_command(commands::playback_volume25),
			find_command(commands::playback_volume0),
			nullptr,
			find_command(commands::playback_auto_play),
			find_command(commands::playback_auto_advance),
			find_command(commands::playback_last_played_pos),
			nullptr,
			find_command(commands::playback_repeat_all),
			find_command(commands::playback_repeat_one),
			find_command(commands::playback_repeat_none),
		};

		// docs/design.md#another-screen: where there is another screen, showing the selection on it, and whether a line
		// there names the picture.
		if (const auto captions = find_command(commands::playback_other_screen_captions); captions && captions->visible)
		{
			result.emplace_back(nullptr);
			result.emplace_back(find_command(commands::view_other_screen));
			result.emplace_back(captions);
		}

		const auto devices = platform::list_audio_playback_devices();

		if (!devices.empty())
		{
			result.emplace_back(nullptr);
			auto heading = std::make_shared<ui::command>();
			heading->text = tt.audio_output_title;
			heading->enable = false;
			result.emplace_back(std::move(heading));

			const auto play_id = _player->play_audio_device_id();

			for (const auto& d : devices)
			{
				auto command = std::make_shared<ui::command>();
				command->text = d.name;
				command->checked = play_id == d.id;
				command->invoke = [this, d]
				{
					_state.change_audio_device(d.id);
					setting.sound_device = d.id;
					invalidate_view(view_invalid::options_save | view_invalid::command_state);
				};

				result.emplace_back(command);
			}
		}

		const auto& display = _state.display_state();

		if (display && display->is_one() && display->_player_media_info.has_multiple_audio_streams)
		{
			result.emplace_back(nullptr);
			auto heading = std::make_shared<ui::command>();
			heading->text = tt.audio_tracks_title;
			heading->enable = false;
			result.emplace_back(std::move(heading));

			auto audio_track_number = 0;
			for (const auto& st : display->_player_media_info.streams)
			{
				if (st.type == av_stream_type::audio)
				{
					++audio_track_number;

					auto command = std::make_shared<ui::command>();
					command->text = format_audio_stream_name(st, audio_track_number);
					command->checked = st.is_playing;
					command->invoke = [this, st]
					{
						_state.change_tracks(-1, st.index);
					};

					result.emplace_back(command);
				}
			}
		}

		const auto subtitles = display && display->is_one() && display->_session ? display->_session->subtitle_info()
		                                                                         : nullptr;

		if (subtitles && !subtitles->offers.empty())
		{
			result.emplace_back(nullptr);
			auto heading = std::make_shared<ui::command>();
			heading->text = tt.subtitles_title;
			heading->enable = false;
			result.emplace_back(std::move(heading));

			auto off = std::make_shared<ui::command>();
			off->text = tt.subtitles_off;
			off->checked = subtitles->choice.is_none();
			off->invoke = [this]
			{
				_state.change_subtitles({});
			};
			result.emplace_back(std::move(off));

			auto subtitle_number = 0;

			for (const auto& offer : subtitles->offers)
			{
				auto command = std::make_shared<ui::command>();
				command->text = format_subtitle_name(offer, ++subtitle_number);
				command->checked = offer.choice == subtitles->choice;
				command->invoke = [this, choice = offer.choice]
				{
					_state.change_subtitles(choice);
				};
				result.emplace_back(std::move(command));
			}
		}

		return result;
	};

	// The keys run the commands in the order they are declared: where two share a key, the first enabled.
	for (const auto id : all_commands())
	{
		if (const auto command = find_command(id)) _command_set.add(command);
	}
}
