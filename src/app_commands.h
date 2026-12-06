// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Command identifier enumeration. Defines all available application commands
// used for menus, toolbars, keyboard shortcuts, and programmatic invocation.

#pragma once

#include "libdesktop/ui.h"

class view_state;
namespace ui
{
	class complete_strategy_t;
}

enum class commands
{
	none = 0,

	browse_back,
	browse_forward,
	browse_next_folder,
	browse_next_group,
	browse_next_item,
	browse_next_item_extend,
	browse_open_containingfolder,
	browse_open_googlemap,
	browse_open_in_file_browser,
	browse_parent,
	browse_previous_folder,
	browse_previous_group,
	browse_previous_item,
	browse_previous_item_extend,
	browse_recursive,
	browse_search,
	edit_copy,
	edit_copy_item_path,
	edit_cut,
	edit_item_auto_color,
	edit_item_auto_document,
	edit_item_auto_straighten,
	edit_item_preview,
	edit_item_color_reset,
	edit_item_save,
	edit_item_save_and_next,
	edit_item_save_and_prev,
	edit_item_save_as,
	edit_paste,
	english,
	exit,
	explore,
	// Explore at the item the command targets: where it was taken on the globe, and when on the timeline.
	explore_item,
	// What Explore's left half shows: Places, the globe, or the calendar of every year.
	explore_places,
	explore_calendar,
	// docs/faces.md#9-the-faces-view: the Faces view, and what it does with the groups and faces selected in it.
	face_confirm,
	// docs/faces.md#92-faces: the pictures and videos the selected faces are in, deleted as Items' Delete deletes.
	face_delete,
	face_follow_placement,
	face_undo_placement,
	face_export,
	face_open_in_folder,
	face_hide,
	face_import,
	face_name,
	// docs/faces.md#93-faces-on-a-picture: Ctrl+F2, naming the one face on the picture shown or selected.
	face_name_picture,
	// docs/faces.md#62-marks: the selected faces are no faces at all.
	face_not_a_face,
	face_reject,
	face_rename_person,
	face_person_search,
	// docs/faces.md#92-faces: the named person shown, in Explore - their years.
	face_person_years,
	face_save_names,
	face_search,
	face_show_again,
	faces,
	favorite,
	favorite_tags,
	filter_items,
	filter_audio,
	filter_photos,
	filter_videos,
	group_album,
	group_artist,
	group_aspect_ratio,
	group_camera,
	group_created,
	group_original,
	group_extension,
	group_file_type,
	group_folder,
	group_genre,
	group_location,
	group_modified,
	group_pixels,
	group_presence,
	group_rating,
	group_shuffle,
	group_size,
	group_toggle,
	group_year,
	import_analyze,
	import_run,
	locate_run,
	// docs/locations.md#places-from-nearby-photos: Undo in Locate's review of places from nearby photos.
	locate_undo,
#ifndef DIFFRACTOR_PACKAGE_UPDATES
	info_new_version,
	info_check_for_updates,
#endif
	keyboard,
	label_approved,
	label_none,
	label_review,
	label_second,
	label_select,
	label_to_do,
	large_font,
	menu_display_options,
	menu_zoom,
	menu_zoom_navigator,
	menu_group,
	menu_group_toolbar,
	menu_language,
	menu_main,
	// The commands a short status bar had no room for, behind the button that stands in for them.
	menu_bar_more,
	menu_navigate,
	menu_open,
	// Open as Items' status bar shows it: the same menu, labelled with what is selected.
	menu_open_status,
	menu_options,
	menu_playback,
	menu_rate_or_label,
	// The session's recent changes, each reopening the items it changed: docs/design.md#recent-changes.
	menu_recent_changes,
	menu_select,
	menu_tools,
	menu_tools_toolbar,
	option_highlight_large_items,
	option_scale_up,
	option_show_rotated,
	option_toggle_details,
	option_toggle_item_size,
	// Options opens the Options view at its top. Sidebar opens it at its Sidebar section, for the sidebar's own
	// Customise sidebar link, and is in no menu. Cancel, help and save are the commands in its status bar.
	options,
	options_cancel,
	options_help,
	options_save,
	options_sidebar,
	pin_item,
	play,
	playback_auto_play,
	playback_auto_advance,
	playback_last_played_pos,
	playback_menu,
	// docs/design.md#another-screen: the picture's date, place and people under it there.
	playback_other_screen_captions,
	playback_repeat_all,
	playback_repeat_none,
	playback_repeat_one,
	// docs/design.md#keyboard: , and . jump back and on through what plays, by Playback's step.
	playback_seek_back,
	playback_seek_forward,
	playback_volume_toggle,
	playback_volume0,
	playback_volume100,
	playback_volume200,
	playback_volume25,
	playback_volume50,
	playback_volume75,
	print,
	rate_1,
	rate_2,
	rate_3,
	rate_4,
	rate_5,
	rate_none,
	rate_rejected,
	refresh,
	repeat_toggle,
	search_related,
	select_all,
	select_invert,
	select_nothing,
	// show_raw_always,
	show_raw_preview,
	// show_raw_this_only,
	slideshow,
	sort_date_created,
	sort_date_original,
	sort_date_modified,
	sort_dates_ascending,
	sort_dates_descending,
	sort_def,
	sort_name,
	sort_names_ascending,
	sort_names_descending,
	sort_size,
	sort_sizes_ascending,
	sort_sizes_descending,
	sync_analyze,
	sync_run,
	tags_run,
	// docs/design.md#undoing-a-bulk-change: Undo in the result of a tag renamed or removed across the collection.
	tags_undo,
	tool_adjust_date,
	tool_burn,
	tool_convert,
	tool_copy_to_folder,
	tool_delete,
	tool_desktop_background,
	tool_edit,
	tool_edit_description,
	tool_edit_metadata,
	tool_eject,
	tool_file_properties,
	tool_import,
	tool_locate,
	tool_move_to_folder,
	tool_movie,
	tool_movie_add,
	tool_movie_add_text,
	tool_movie_open,
	tool_movie_relink,
	tool_movie_remove,
	tool_movie_render,
	tool_movie_save,
	tool_movie_select_all,
	tool_movie_send_to_end,
	tool_new_folder,
	tool_open_with,
	// Re-plans the active task view after a run, so its results are never mistaken for a live plan.
	tool_refresh,
	tool_rename,
	tool_rotate_anticlockwise,
	tool_rotate_clockwise,
	tool_rotate_reset,
	// Runs whichever task view is active: rename, convert, metadata, or adjust date.
	tool_run,
	tool_save_current_video_frame,
	tool_scan,
	// Share where the system has a share sheet, an email draft where it does not.
	tool_share,
	tool_sync,
	tool_tag,
	verbose_metadata,
	view_cancel,
	view_close,
	view_favorite_tags,
	view_fullscreen,
	view_help,
	view_items,
	view_maximize,
	view_minimize,
	view_restore,
	view_show_sidebar,
	view_other_screen,
	view_zoom,
	view_zoom_fit,
	view_zoom_fit_width,
	view_zoom_fill,
	view_zoom_toggle_fit,
	view_zoom_in,
	view_zoom_pane_flip,
	view_zoom_out,
	view_zoom_100,
	view_zoom_navigator_auto_hide,
	view_zoom_navigator_off,
};

// Every command's name, as an agent or a script calls it: its identifier above. Empty for none.
std::string_view command_name(commands id);
std::optional<commands> command_from_name(std::string_view name);
// Every command but none, in the order the enumeration declares them.
const std::vector<commands>& all_commands();

using command_info_ptr = std::shared_ptr<ui::command>;
using commands_map = core::hash_map<commands, command_info_ptr>;
// The group each command falls in (util_interfaces.h): Diffractor's own, kept beside its commands, which carry none.
using command_groups = core::hash_map<commands, command_group>;

struct command_accelerator
{
	commands id = commands::none;
	platform::keyboard_accelerator_t key;
};

// The shipped key bindings. A table rather than a run of assignments so the set can be inspected -
// nothing else can tell whether two commands have quietly claimed the same key.
std::vector<command_accelerator> default_keyboard_accelerators();
inline platform::keyboard_accelerator_t close_view_shortcut()
{
	return {platform::key::f4, platform::keyboard_accelerator_t::primary};
}

// Configured external tools accept one {item-path}; the Open menu therefore offers them only for a
// single selected file. Association handlers keep their separate whole-selection contract.
core::file_path selected_external_tool_target(const df::item_set& selected_items);
quadd rotate_command_crop_bounds(sizei dimensions, core::orientation stored_orientation, simple_transform transform,
                                 bool show_rotated);

// docs/design.md#recent-changes: what a paste or a drop of files made, kept among the session's recent changes. Either
// makes one path for each it was given, in order, folders among them. `given` holds what it was given, with which of
// those are folders - read before it ran, as a move takes them away - so the change counts the items made, not the
// sidecars that went with them, and where it moved them, a change made to one earlier in the session follows it.
void record_dropped_files(view_state& s, icon_index icon, std::string_view title,
                          const std::vector<core::file_path>& given, const std::vector<bool>& given_is_folder,
                          const core::paths& made, bool is_move);
// Which of the paths a paste or a drop is given are folders.
std::vector<bool> folders_among(const std::vector<core::file_path>& paths);

using destination_folder_enumerator = std::function<core::folder_paths(const core::folder_path&)>;
// The user's own folders a destination is often one of, whether or not the collection holds them - home, Desktop,
// Documents, Downloads, the media folders and the sync clients', with the folders in each - and what each weighs in
// the ranking. Read on a worker.
using destination_places_reader = std::function<df::folder_counts()>;

// `dialog`, the id of a dialog's frame where given, is what a double-click on a folder answers; `read_places` gives
// the user's own folders, none where it is not given.
std::unique_ptr<ui::complete_strategy_t> make_destination_folder_auto_complete_for_test(
	view_state& state, std::shared_ptr<const df::folder_counts> folders,
	destination_folder_enumerator enumerate_child_folders = {}, ui::frame_id dialog = 0,
	destination_places_reader read_places = {});
