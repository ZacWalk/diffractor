// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What one opened display shows: the item or items on screen, their textures and decoders,
// the player session, zoom and panorama views, comparison, and the subtitles and media controls drawn
// over them. Split from model.h so the many files that only need view_state do not compile the audio and
// video headers this depends on.

#pragma once

#include "model.h"
#include "lib64/host/session.h"
#include "libdesktop/ui/selectable_text.h"
#include "av_format.h"
#include "av_player.h"
#include "av_sid.h"
#include "av_tracker.h"

class document_state;
class sid_monitor_motion;
class tracker_monitor_motion;

class display_state_t final : public std::enable_shared_from_this<display_state_t>
{
public:
	async_strategy& _async;
	common_display_state_t& _common;

	bool _comparing = false;
	df::comparison_zoom_state _comparison_zoom;

	std::shared_ptr<av_session> _session;
	// Bumped whenever the session is torn down or superseded. An open that completes after a bump has
	// lost the display and must close what it was handed, not publish it. UI thread only.
	uint32_t _av_generation = 0;
	// The position a display with no session draws at; see playback_position.
	std::optional<double> _position_override;

	core::blob _selected_item_data;
	// The panel's document of a file with no viewer: _selected_item_data decoded as text, or a dump of
	// it. Set with the bytes, and keeps its selection while the panel is rebuilt.
	std::shared_ptr<document_state> _document;
	// The one selection the panel's texts share - the title, the description and its fields, the metadata's prose -
	// which a press on one gives the keyboard, as _document's does, and which outlasts the panel being rebuilt.
	ui::selectable_texts_ptr _texts = std::make_shared<ui::selectable_texts>();
	std::vector<archive_item> _archive_items;
	// What the user made of each table the stack shows - the widths dragged and the column sorted by - by the
	// table's name, so the table a rebuilt stack makes for the same selection carries on from them. UI thread only.
	struct table_choice
	{
		std::vector<double> sizes;
		int sort_column = -1;
		bool ascending = true;
	};
	std::map<std::string, table_choice, std::less<>> _table_choices;
	av_media_info _player_media_info;
	// Set once the full-file metadata scan (or player open) has completed for this display item.
	// Reading the whole file finishes hydrating a cloud-only placeholder, so this is the point at
	// which a previously offline item can be safely re-indexed to pick up its real metadata.
	bool _full_metadata_loaded = false;
	// A still's _player_media_info is read from its file as of this modified time. Once the item reports a newer one
	// (a write here, or an edit made in Explorer), the file is read again, so Windows' own fields and the metadata
	// blocks match the item's. UI thread only.
	bool _media_info_scanned = false;
	core::date_t _media_info_version;
	uint32_t _media_info_generation = 0;

	// The decoder could not make sense of this file, so there is nothing to play or show. The panel
	// falls back to a hex dump of the bytes, which at least says what the file really is.
	bool _av_open_failed = false;

	texture_state_ptr _selected_texture1;
	texture_state_ptr _selected_texture2;

	df::item_element_ptr _item1;
	df::item_element_ptr _item2;

	// Painted track width, used only to quantise scrubber redraws to whole pixels.
	mutable int _scrubber_width = 0;

	int _hover_scrubber_pos = -1;
	mutable int _time_width = 0;
	int _next_photo_tick = 0;
	// Latches the end of the current clip until the queued pause/seek has actually taken effect.
	bool _media_end_handled = false;

	core::pixel_difference_result _pixel_difference = core::pixel_difference_result::unknown;
	int _last_scrubber_pos = -1;
	int _last_duration = -1;
	int _last_seconds = -1;

	std::string _duration;
	std::string _time;

	// Edit's trim of this video or sound, which the scrubber marks: seconds on the timeline, an end of 0 being
	// the media's end. Both 0 when nothing is trimmed.
	double _trim_start = 0.0;
	double _trim_end = 0.0;
	// Edit can set the trim: the scrubber offers a handle at each end of the track to drag it with.
	bool _trim_handles = false;

	// Edit's preview of a video saved without its sound: whichever session plays this item plays silently.
	bool _mute_preview = false;

	core::const_surface_ptr _hover_surface;

	mutable render::vertices_ptr _audio_verts;
	mutable pointi _audio_element_offset;
	// Where the visualizer's bars go, in the audio panel's coordinates, as it last laid them out.
	mutable recti _audio_element_bounds;
	mutable float _audio_element_alpha = 1.0f;
	// The audio panel as last drawn, in the view's pixels, which holds the bars and their shadows.
	mutable recti _audio_panel_bounds;
	// The other screen's visualizer: bars of its own in its own band, brought up to date with the window's.
	mutable render::vertices_ptr _other_audio_verts;
	mutable pointi _other_audio_element_offset;
	mutable recti _other_audio_element_bounds;
	mutable float _other_audio_element_alpha = 1.0f;
	// Where what update_for_present last brought up to date is drawn, for present_bounds, and whether any of
	// it has no such place yet.
	mutable recti _present_bounds;
	mutable bool _present_whole = false;
	// Where what update_for_present last invalidated is drawn (e.g. tracker or SID monitor panel), and whether
	// any invalidation needs the whole view.
	mutable recti _invalid_bounds;
	mutable bool _invalid_whole = false;
	// The media scrubber as last drawn, in the view's pixels.
	mutable recti _scrubber_bounds;

	// The SID tune playing here: the session reads its samples through a WAV stream, and the SID monitor
	// reads the chip's state beside them. The tune and the voices the user silenced are this display's
	// choice, so they survive reopening the session for another tune. UI thread only.
	std::shared_ptr<lib64::host::sid_tune_render> _sid;
	int _sid_song = 0;
	lib64::host::sid_voice_mix _sid_mix;
	// What of the SID monitor moves with the music, as the monitor last placed it, so each present can bring
	// it up to the session's position without the scene being rebuilt, and the monitor as last drawn, in the
	// view's pixels. UI thread only.
	mutable std::shared_ptr<sid_monitor_motion> _sid_motion;
	mutable recti _sid_monitor_bounds;
	// The other screen's SID monitor moves parts of its own, placed where it draws them.
	mutable std::shared_ptr<sid_monitor_motion> _other_sid_motion;
	std::shared_ptr<tracker_tune_render> _tracker;
	tracker_channel_mix _tracker_mix;
	// Last pattern position painted; only a changed row or meter tick earns a scene rebuild.
	mutable double _tracker_drawn_time = -1;
	mutable double _tracker_drawn_position = -1;
	mutable uint64_t _tracker_drawn_revision = 0;
	// The tracker monitor panel as last drawn, in the view's pixels, and its cached texture updater so
	// smooth scrolling presents in place via redraw() without rebuilding the window's scene.
	mutable recti _tracker_panel_bounds;
	mutable std::shared_ptr<tracker_monitor_motion> _tracker_motion;
	// Where the tracker monitor's pattern was left - following the playhead, or scrolled to a row - and the
	// first of its channels shown, so a rebuilt panel carries on from them. UI thread only.
	bool _tracker_follow = true;
	int _tracker_top_row = 0;
	int _tracker_first_channel = 0;

	// The Commodore 64 running a program from this display's disk, tape, cartridge or program file, in place
	// of its listing; empty while the listing shows. The keys held on it, and the texture its pictures are
	// uploaded into, with the number of the picture last uploaded, the state last drawn and where the picture
	// was last drawn, in the view's pixels. UI thread only.
	std::shared_ptr<lib64::host::session> _c64;
	mutable lib64::host::keyboard _c64_keyboard;
	mutable render::texture_ptr _c64_texture;
	mutable uint64_t _c64_frame_number = 0;
	mutable lib64::host::session::status _c64_drawn_status = lib64::host::session::status::starting;
	mutable recti _c64_picture_bounds;

	// The subtitles the user picked from the menu for this item; empty while the settings choose. Kept
	// across a reopen for another track. UI thread only.
	std::optional<subtitle_choice> _subtitle_choice;
	// The textures of the subtitle bitmaps on show, keyed by the surface each was uploaded from, so a line
	// is uploaded once however many frames it stays up. UI thread only.
	mutable std::vector<std::pair<core::const_surface_ptr, render::texture_ptr>> _subtitle_textures;
	// What draw_subtitles last drew, as subtitle_events::shown_key names it, and the key a repaint has been
	// asked for since then - each change is asked for once.
	mutable uint64_t _subtitles_drawn_key = 0;
	mutable uint64_t _subtitles_requested_key = 0;
	// The top of the media controls floating over the picture while the media view draws it, in the
	// view's pixels; zero when none float there.
	int _overlay_top = 0;
	// docs/design.md#another-screen: the top of the caption under the picture while the other screen draws it, in that
	// screen's pixels, and how far it has faded in; zero while none shows.
	int _other_overlay_top = 0;
	float _other_overlay_alpha = 0.0f;

	int _compare_hover_loc = 0;
	int _compare_video_pos = 0;
	bool _compare_video_synced = false;
	std::array<sizei, 2> _compare_pane_extents{};
	bool _temporary_zoom = false;
	uint64_t _zoom_activity_generation = 0;
	double _zoom_activity_time = 0.0;
	float _zoom_overlay_alpha = 1.0f;
	recti compare_control_bounds;
	recti _compare_bounds;
	recti _compare_limits;
	recti _compare_video_control_bounds;
	recti _compare_video_scrubber_bounds;
	// Clickable A and B pane markers. Two entries while both images show; only the first while magnified.
	mutable std::array<recti, 2> _pane_marker_bounds;
	bool _can_compare = false;
	bool _is_compare_video = false;
	bool _comparison_eligible = false;
	bool _is_one = false;
	bool _is_two = false;
	bool _is_multi = false;
	bool _can_zoom = false;

	struct zoom_layout_state
	{
		sized source_extent;
		sized viewport_extent;
		pointd viewport_origin;
		pointd pending_source_anchor;
		pointd pending_client_anchor;
		bool pending_reanchor = false;
	};

	std::array<zoom_layout_state, 2> _zoom_layouts;
	// The other screen's picture as it last laid it out, in that screen's pixels; empty while it shows none.
	zoom_layout_state _other_zoom_layout;
	// The declaration request this display has already queued. Held here rather than on the session
	// because the session outlives every display: a read released with its display publishes nothing,
	// and the next display is the thing that should ask again.
	core::file_path _panorama_read_path;
	sizei _panorama_read_source;
	core::date_t _panorama_read_modified;

	std::vector<df::const_image_ptr> _images;
	std::vector<core::const_surface_ptr> _surfaces;
	// UI-owned, index-aligned with _images/_surfaces so a collage cell can name the item it shows.
	df::item_elements _collage_source_items;
	mutable std::vector<render::texture_ptr> _textures;
	size_t _selection_item_count = 0;
	static constexpr size_t max_surfaces = 24;
	pointi media_offset;

	ui::animate_alpha _loading_alpha_animation;

	explicit display_state_t(async_strategy& async, common_display_state_t& common) : _async(async), _common(common) {}

	// A display left with its machine still running ends it: nothing else would.
	~display_state_t()
	{
		if (_c64) _c64->stop();
	}

	display_state_t(const display_state_t&) = delete;
	display_state_t& operator=(const display_state_t&) = delete;

	void populate(const view_state& state);

	bool is_one() const { return _is_one; }

	bool is_two() const { return _is_two; }

	// Two selected files is cardinality; comparison is the separate claim that the pair is like with like.
	bool is_comparison() const { return _is_two && _comparison_eligible; }

	render_valid update_for_present(double time_now) const;
	// Where what the last update_for_present brought up to date is drawn, in the view's pixels, when it said
	// present: the window shows it again there alone. Empty when that is not known, for the whole view.
	recti present_bounds() const { return _present_whole ? recti{} : _present_bounds; }
	recti invalid_bounds() const { return _invalid_whole ? recti{} : _invalid_bounds; }
	// Draws the subtitles on show over the video frame last drawn, scaled from the video's pixels to the
	// picture. Lines at the bottom rise clear of the media controls while those show - and, on the other screen,
	// where nothing else floats over the picture, of its caption.
	void draw_subtitles(render::draw_context& dc, bool other_screen = false) const;

	double media_pos() const { return _session ? _session->last_frame_time() : 0.0; }

	// Where playback stands for what the monitors draw now: the session's clock, or - for a display drawn apart
	// from any session, as Movie draws an audio clip a frame at a time - the moment that frame shows.
	double playback_position(const double time_now) const
	{
		if (_position_override) return *_position_override;
		return _session ? _session->pos(time_now) : 0.0;
	}

	double media_start() const { return _player_media_info.start; }

	double media_end() const
	{
		// A SID tune's stream is declared long enough for any tune, and the tune ends where its render says.
		return _sid && _player_media_info.has_audio ? std::min(_player_media_info.end, _sid->end_seconds())
		                                            : _player_media_info.end;
	}

	// A SID tune heard to its end, which the session cannot know of: its stream runs on in silence.
	bool sid_has_ended(const double time_now) const
	{
		return _sid && _session && _session->pos(time_now) >= _sid->end_seconds();
	}

	bool comparing() const { return _comparing; }

	static constexpr size_t zoom_pane_index(const df::zoom_pane pane) noexcept
	{
		return pane == df::zoom_pane::primary ? 0 : 1;
	}

	df::zoom_pane active_zoom_pane() const noexcept
	{
		return _is_two ? _comparison_zoom.active() : df::zoom_pane::primary;
	}

	void active_zoom_pane(const df::zoom_pane pane)
	{
		if (_is_two && _comparison_zoom.active() != pane)
		{
			// The pane you switch to always adopts the scale and center you were just looking at.
			_comparison_zoom.active(pane);
			mark_zoom_activity();
			_async.invalidate_view(view_invalid::view_layout | view_invalid::view_redraw | view_invalid::command_state |
			                       view_invalid::controller);
		}
	}

	void flip_zoom_pane()
	{
		if (!_is_two) return;
		active_zoom_pane(df::comparison_zoom_state::other(_comparison_zoom.active()));
	}

	void active_zoom_pane_at(const pointd location)
	{
		// Magnified there is no left or right to hit test, so the pointer never chooses the pane.
		if (!_is_two || is_zoom_mode()) return;
		for (const auto pane : {df::zoom_pane::primary, df::zoom_pane::secondary})
		{
			const auto& layout = _zoom_layouts[zoom_pane_index(pane)];
			const rectd pane_bounds(layout.viewport_origin, layout.viewport_extent);
			if (pane_bounds.contains(location))
			{
				active_zoom_pane(pane);
				return;
			}
		}
	}

	const df::zoom_view_state& current_zoom_state() const noexcept
	{
		return _is_two ? _comparison_zoom.active_state() : _common._zoom;
	}

	zoom_layout_state& current_zoom_layout() noexcept { return _zoom_layouts[zoom_pane_index(active_zoom_pane())]; }

	const zoom_layout_state& current_zoom_layout() const noexcept
	{
		return _zoom_layouts[zoom_pane_index(active_zoom_pane())];
	}

	pointd zoom_anchor_at(const pointd location) const noexcept
	{
		return location - current_zoom_layout().viewport_origin;
	}

	template <class Mutator> void mutate_zoom(Mutator&& mutator)
	{
		if (_is_two) _comparison_zoom.mutate(std::forward<Mutator>(mutator));
		else mutator(_common._zoom);
	}

	bool zoom() const { return _can_zoom && current_zoom_state().is_magnified(zoom_fit_scale()); }

	bool is_zoom_mode() const { return _can_zoom && (_temporary_zoom || !current_zoom_state().is_fit()); }

	uint64_t zoom_activity_generation() const noexcept { return _zoom_activity_generation; }

	void mark_zoom_activity() noexcept
	{
		++_zoom_activity_generation;
		_zoom_activity_time = core::now();
	}

	bool zoom_interactive(const double time_now) const noexcept { return time_now - _zoom_activity_time < 0.15; }

	void zoom(const bool zoom)
	{
		const auto state_changes = zoom ? !this->zoom() : !current_zoom_state().is_fit();
		if (state_changes)
		{
			stop_slideshow();

			if (zoom && panorama_projects())
			{
				enter_panorama_projection();
				return;
			}

			mutate_zoom([zoom](df::zoom_view_state& state)
			{
				if (zoom) state.set_explicit(1.0);
				else state.fit();
			});
			mark_zoom_activity();
			_async.invalidate_view(view_invalid::app_layout | view_invalid::view_layout | view_invalid::tooltip |
			                       view_invalid::controller);
		}
	}

	int zoom_scale_percent() const
	{
		return core::round(current_zoom_state().effective_scale(zoom_fit_scale()) * 100.0);
	}

	void adjust_zoom_scale(const int direction, const pointd anchor)
	{
		if (direction == 0) return;

		if (is_panorama_projected())
		{
			panorama_step_fov(direction);
			return;
		}

		if (direction > 0 && panorama_projects() && current_zoom_state().is_fit())
		{
			enter_panorama_projection();
			return;
		}

		if (direction > 0 && panorama_enters_at_100())
		{
			zoom_100(anchor);
			return;
		}

		auto& layout = current_zoom_layout();
		const auto source_anchor = current_zoom_state().source_point_at(layout.source_extent, layout.viewport_extent,
		                                                                zoom_fit_scale(), anchor);
		mutate_zoom([&](df::zoom_view_state& state)
		{ state.step(direction, zoom_fit_scale(), layout.source_extent, layout.viewport_extent, anchor); });
		mark_zoom_activity();
		if (!current_zoom_state().is_fit())
		{
			layout.pending_source_anchor = source_anchor;
			layout.pending_client_anchor = layout.viewport_origin + anchor;
			layout.pending_reanchor = true;
		}
		_async.invalidate_view(view_invalid::app_layout | view_invalid::view_layout | view_invalid::view_redraw |
		                       view_invalid::controller);
	}

	void adjust_zoom_scale(const int direction)
	{
		if (direction == 0) return;
		const auto& layout = current_zoom_layout();
		const pointd anchor{layout.viewport_extent.Width / 2.0, layout.viewport_extent.Height / 2.0};

		if (is_panorama_projected())
		{
			panorama_step_fov(direction);
			return;
		}

		if (direction > 0 && panorama_projects() && current_zoom_state().is_fit())
		{
			enter_panorama_projection();
			return;
		}

		if (direction > 0 && panorama_enters_at_100())
		{
			zoom_100(anchor);
			return;
		}

		mutate_zoom([&](df::zoom_view_state& state)
		{ state.step(direction, zoom_fit_scale(), layout.source_extent, layout.viewport_extent, anchor); });
		mark_zoom_activity();
		_async.invalidate_view(view_invalid::app_layout | view_invalid::view_layout | view_invalid::view_redraw |
		                       view_invalid::controller);
	}

	void zoom_100()
	{
		const auto& layout = current_zoom_layout();
		zoom_100({layout.viewport_extent.Width / 2.0, layout.viewport_extent.Height / 2.0});
	}

	void zoom_100(const pointd anchor)
	{
		// zoom.md: 100% means one source pixel per device pixel, and a sphere has no such pixel. Asking
		// for actual size is asking for what the file stores, so it leaves the projection - visibly,
		// because the zoom chrome's control says which of the two is in force.
		if (declares_equirectangular()) _common._panorama.flat = true;

		auto& layout = current_zoom_layout();
		const auto source_anchor = current_zoom_state().source_point_at(layout.source_extent, layout.viewport_extent,
		                                                                zoom_fit_scale(), anchor);
		const auto old_scale = current_zoom_state().effective_scale(zoom_fit_scale());
		mutate_zoom([&](df::zoom_view_state& state)
		{ state.set_anchored(1.0, old_scale, layout.source_extent, layout.viewport_extent, anchor); });
		mark_zoom_activity();
		layout.pending_source_anchor = source_anchor;
		layout.pending_client_anchor = layout.viewport_origin + anchor;
		layout.pending_reanchor = true;
		_async.invalidate_view(view_invalid::app_layout | view_invalid::view_layout | view_invalid::view_redraw |
		                       view_invalid::controller);
	}

	void zoom_fit_variant(const df::zoom_scale_mode mode)
	{
		const auto& layout = current_zoom_layout();
		mutate_zoom([&](df::zoom_view_state& state)
		{
			if (mode == df::zoom_scale_mode::fit_width) state.fit_width(layout.source_extent, layout.viewport_extent);
			else if (mode == df::zoom_scale_mode::fill) state.fill(layout.source_extent, layout.viewport_extent);
			else state.fit();
		});
		mark_zoom_activity();
		_async.invalidate_view(view_invalid::app_layout | view_invalid::view_layout | view_invalid::view_redraw |
		                       view_invalid::controller);
	}

	void zoom_scale(const double scale)
	{
		const auto& layout = current_zoom_layout();
		const pointd anchor{layout.viewport_extent.Width / 2.0, layout.viewport_extent.Height / 2.0};
		const auto old_scale = current_zoom_state().effective_scale(zoom_fit_scale());
		mutate_zoom([&](df::zoom_view_state& state)
		{ state.set_anchored(scale, old_scale, layout.source_extent, layout.viewport_extent, anchor); });
		mark_zoom_activity();
		_async.invalidate_view(view_invalid::app_layout | view_invalid::view_layout | view_invalid::view_redraw |
		                       view_invalid::controller);
	}

	double zoom_fit_scale() const
	{
		const auto& layout = current_zoom_layout();
		return df::zoom_view_state::fit_scale(layout.source_extent, layout.viewport_extent, setting.scale_up);
	}

	double zoom_fit_scale(const df::zoom_pane pane) const
	{
		const auto& layout = _zoom_layouts[zoom_pane_index(pane)];
		return df::zoom_view_state::fit_scale(layout.source_extent, layout.viewport_extent, setting.scale_up);
	}

	void zoom_layout(const sized source, const sized viewport, const pointd viewport_origin,
	                 const df::zoom_pane pane = df::zoom_pane::primary)
	{
		auto& layout = _zoom_layouts[zoom_pane_index(pane)];
		layout.source_extent = source;
		layout.viewport_extent = viewport;
		layout.viewport_origin = viewport_origin;
		auto& state = _is_two ? _comparison_zoom.state(pane) : _common._zoom;
		state.update_source(source, zoom_fit_scale(pane));
		state.update_fit_variant(source, viewport, setting.scale_up);
		if (layout.pending_reanchor)
		{
			state.center_source_point_at(layout.pending_source_anchor, source, viewport, zoom_fit_scale(pane),
			                             layout.pending_client_anchor - viewport_origin);
			layout.pending_reanchor = false;
		}
	}

	const df::zoom_view_state& zoom_state() const noexcept { return current_zoom_state(); }

	const df::zoom_view_state& zoom_state(const df::zoom_pane pane) const noexcept
	{
		return _is_two ? _comparison_zoom.state(pane) : _common._zoom;
	}

	void restore_zoom_state(const df::zoom_view_state& state)
	{
		mutate_zoom([&](df::zoom_view_state& current) { current = state; });
		_temporary_zoom = false;
		mark_zoom_activity();
		_async.invalidate_view(view_invalid::app_layout | view_invalid::view_layout | view_invalid::view_redraw |
		                       view_invalid::controller);
	}

	void inspect_at_100(const pointd anchor)
	{
		// zoom.md: one mechanism, two durations. A declared sphere is a sphere under a held button too,
		// and the pointer aims it from the moment of the press.
		if (panorama_projects())
		{
			enter_panorama_projection(true);
			panorama_look_at(anchor);
			return;
		}

		auto& layout = current_zoom_layout();
		const auto source_anchor = current_zoom_state().source_point_at(layout.source_extent, layout.viewport_extent,
		                                                                zoom_fit_scale(), anchor);
		const auto old_scale = current_zoom_state().effective_scale(zoom_fit_scale());
		mutate_zoom([&](df::zoom_view_state& state)
		{ state.set_anchored(1.0, old_scale, layout.source_extent, layout.viewport_extent, anchor); });
		mark_zoom_activity();
		layout.pending_source_anchor = source_anchor;
		layout.pending_client_anchor = layout.viewport_origin + anchor;
		layout.pending_reanchor = true;
		_temporary_zoom = true;
		_async.invalidate_view(view_invalid::app_layout | view_invalid::view_layout | view_invalid::view_redraw |
		                       view_invalid::controller);
	}

	void commit_inspect()
	{
		if (_temporary_zoom)
		{
			_temporary_zoom = false;
			mark_zoom_activity();
			_async.invalidate_view(view_invalid::view_redraw | view_invalid::controller);
		}
	}

	bool is_temporary_zoom() const noexcept { return _temporary_zoom; }

	void zoom_center(const pointd center)
	{
		const auto scale = current_zoom_state().effective_scale(zoom_fit_scale());
		mutate_zoom([&](df::zoom_view_state& state) { state.set_explicit(scale, center); });
		mark_zoom_activity();
		_async.invalidate_view(view_invalid::view_layout | view_invalid::view_redraw);
	}

	// Moving the centre only. No button was pressed, so the sweep must not decide the scale for the
	// user and lose the fit variant they chose. This runs on plain pointer movement, so it asks for a
	// redraw and not a layout: nothing set_center touches changes a measured extent, and re-measuring
	// the media column on every sample of a sweep is a cost paid for nothing.
	void look_around_center(const pointd center)
	{
		mutate_zoom([&](df::zoom_view_state& state) { state.set_center(center); });
		mark_zoom_activity();
		_async.invalidate_view(view_invalid::view_redraw);
	}

	// zoom.md: the display's own question, wider than what the file declares. The shape fallback
	// lives on the metadata record beside the declaration.
	bool displays_as_panorama() const
	{
		if (!_is_one || !_item1) return false;
		const auto md = _item1->metadata();
		return md && md->displays_as_panorama();
	}

	// zoom.md: the file declares a sphere, so the viewer can put the user inside it. Only
	// equirectangular: cylindrical names no vertical mapping the file agrees on, and `unspecified`
	// names no projection at all, so both keep the flat treatment.
	bool declares_equirectangular() const
	{
		if (!_is_one || !_item1) return false;
		const auto md = _item1->metadata();
		// Dimensions are what the coverage is derived from, so an item the scan has not measured yet
		// cannot be stood inside - the sidecar merge sets the declaration without ever seeing a pixel.
		return md && md->panorama == prop::panorama_projection::equirectangular && !md->dimensions().is_empty();
	}

	// Whether the next magnified draw is a projection. The flat override is per item and visible in
	// the zoom chrome, so this is never a hidden mode.
	bool panorama_projects() const
	{
		if (!declares_equirectangular() || _common._panorama.flat) return false;

		// The sphere is described in the file's stored pixel grid, so a file that also asks to be
		// rotated for display would be sampled in a space its own metadata does not describe. Shown
		// flat rather than shown wrong; vanishingly rare, because a stitcher writes the panorama the
		// way up it means it.
		return !setting.show_rotated || !_selected_texture1 ||
		       _selected_texture1->display_orientation() == core::orientation::top_left;
	}

	// Whether the next magnified draw is a projection. Inspect zoom is included: zoom.md makes it and
	// zoom mode two durations of one mechanism sharing one renderer, so press-and-hold on a declared
	// sphere shows the sphere. The flat override is per item and visible in the zoom chrome, so this
	// is never a hidden mode.
	bool is_panorama_projected() const { return is_zoom_mode() && panorama_projects(); }

	const panorama_session& panorama() const noexcept { return _common._panorama; }

	panorama_request panorama_draw_request() const
	{
		if (!is_panorama_projected()) return {};
		return {true, _common._panorama.geometry, _common._panorama.view};
	}

	// Keyed on the path so a second panorama opens at its own centre. Declaration currency also
	// includes source dimensions: replacing a file at the same path must reread its crop geometry,
	// while ordinary repopulation must not throw away where the user is looking or the flat/projected
	// choice they made.
	void panorama_item(const core::file_path path, const sizei source, const core::date_t modified)
	{
		auto& session = _common._panorama;

		if (session.path == path && session.source == source && session.modified == modified) return;

		const auto same_path = session.path == path;

		session.path = path;
		session.source = source;
		session.modified = modified;
		session.geometry = prop::panorama_geometry::assumed(source);
		session.resolved = false;
		session.reset_view_on_resolve = !same_path;
		if (!same_path)
		{
			session.flat = false;
			session.view.reset(session.geometry);
		}
	}

	// The declared coverage, once the file has answered. Applied only while the item and source size
	// it was read for are still on screen. Declaration currency is separate from the user's camera
	// and flat/projected choice, so a same-path declaration refresh does not reset either.
	void panorama_geometry(const core::file_path path, const prop::panorama_geometry& declared, const sizei source,
	                       const core::date_t modified)
	{
		auto& session = _common._panorama;

		if (session.path != path || session.source != source || session.modified != modified || session.resolved)
			return;

		const auto resolved = prop::panorama_geometry::resolve(declared, source);

		if (!resolved.is_valid()) return;

		session.geometry = resolved;
		session.resolved = true;
		if (session.reset_view_on_resolve)
		{
			session.view.reset(session.geometry);
			session.reset_view_on_resolve = false;
		}
		_async.invalidate_view(view_invalid::view_redraw);
	}

	// docs/zoom.md#standing-inside-an-equirectangular-panorama: the projection is a state the user can change,
	// so it has a control that shows which one is on. Leaving the projection lands on the flat picture at 100%,
	// which is the answer someone asking for the pixels wanted.
	void toggle_panorama_projection()
	{
		if (!declares_equirectangular()) return;

		_common._panorama.flat = !_common._panorama.flat;

		if (_common._panorama.flat) zoom_100();
		else _common._panorama.view.reset(_common._panorama.geometry);

		mark_zoom_activity();
		_async.invalidate_view(view_invalid::app_layout | view_invalid::view_layout | view_invalid::view_redraw |
		                       view_invalid::controller);
	}

	// A drag turns the world under the pointer. The whole gesture is recomputed from its origin
	// against the view it started from, for the same reason panning is: coalesced or dropped move
	// messages must not change where the drag ends up.
	void panorama_drag(const pointd client_delta, const panorama_view& start)
	{
		const auto& layout = current_zoom_layout();
		_common._panorama.view.drag(client_delta, layout.viewport_extent, start);
		mark_zoom_activity();
		_async.invalidate_view(view_invalid::view_redraw);
	}

	// An interrupted look puts the camera back where the gesture found it, the same undo a cancelled
	// pan gets.
	void restore_panorama_view(const panorama_view& view)
	{
		_common._panorama.view = view;
		mark_zoom_activity();
		_async.invalidate_view(view_invalid::view_redraw);
	}

	// The field-of-view ladder replaces the zoom ladder while projected. Stepping out from the widest
	// stop leaves magnification entirely, which is the same shape as zoom.md L2 stepping out to Fit.
	void panorama_step_fov(const int direction)
	{
		if (direction == 0) return;

		if (!_common._panorama.view.step_fov(direction))
		{
			zoom(false);
			return;
		}

		mark_zoom_activity();
		_async.invalidate_view(view_invalid::view_redraw | view_invalid::controller);
	}

	// Entering a projection is entering zoom mode: the scale it carries is what makes the mode
	// active and what the flat picture returns to, and it is never what the projected draw uses.
	void enter_panorama_projection(const bool temporary = false)
	{
		const auto fit = zoom_fit_scale();
		const auto scale = fit < 1.0 ? 1.0 : fit * 1.5;
		mutate_zoom([scale](df::zoom_view_state& state) { state.set_explicit(scale); });
		_common._panorama.view.reset(_common._panorama.geometry);
		_temporary_zoom = temporary;
		mark_zoom_activity();
		_async.invalidate_view(view_invalid::app_layout | view_invalid::view_layout | view_invalid::view_redraw |
		                       view_invalid::controller);
	}

	// Where a held pointer is aiming. Positional, like the flat inspect traversal it replaces: the
	// viewport maps the whole file, so crossing it looks all the way round.
	void panorama_look_at(const pointd local)
	{
		const auto& layout = current_zoom_layout();
		_common._panorama.view.aim(local, layout.viewport_extent, _common._panorama.geometry);
		mark_zoom_activity();
		_async.invalidate_view(view_invalid::view_redraw);
	}

	// zoom.md: look around a flat wide picture. No button is held, so press-and-hold inspect zoom is
	// untouched. A projected panorama is excluded: it is looked around by dragging, and following a
	// resting pointer as well would give one picture two answers to the same movement.
	bool is_looking_around() const
	{
		return is_zoom_mode() && !_temporary_zoom && displays_as_panorama() && !panorama_projects();
	}

	// zoom.md: a 12000x1000 stitch fitted to a browsing window is a bright line, so the ladder's first
	// stop above fit is still nothing to read. Entering zoom on a panorama goes straight to 100%,
	// where the strip is legible and the pointer can sweep it. Only when 100% is a step up: a small
	// declared panorama scaled up to fill the window is already past it, and the shortcut would answer
	// a zoom in by zooming out.
	bool panorama_enters_at_100() const
	{
		return current_zoom_state().is_fit() && displays_as_panorama() && zoom_fit_scale() < 1.0;
	}

	// The pointer maps onto the source-space centre, so crossing the viewport sweeps the whole
	// width. The vertical axis is pinned unless the picture is taller than the viewport at this
	// scale: without something to see up there, following the pointer is only jitter.
	void look_around_at(const pointd local)
	{
		const auto& layout = current_zoom_layout();
		const auto viewport = layout.viewport_extent;
		const auto source = layout.source_extent;
		if (viewport.Width <= 0.0 || viewport.Height <= 0.0 || source.Width <= 0.0 || source.Height <= 0.0) return;

		const auto scale = current_zoom_state().effective_scale(zoom_fit_scale());
		const auto center = df::zoom_view_state::look_around_center(local, source, viewport, scale);

		if (current_zoom_state().center() == center) return;

		look_around_center(center);
	}

	void pan_zoom(const pointd client_delta, const df::zoom_view_state& start)
	{
		const auto& layout = current_zoom_layout();
		mutate_zoom([&](df::zoom_view_state& state)
		{
			state = start;
			const auto scale = state.effective_scale(zoom_fit_scale());
			state.pan_source({-client_delta.X / scale, -client_delta.Y / scale}, layout.source_extent,
			                 layout.viewport_extent, zoom_fit_scale());
		});
		mark_zoom_activity();
		_async.invalidate_view(view_invalid::view_layout | view_invalid::view_redraw);
	}

	void pan_zoom_by(const pointd client_delta)
	{
		const auto& layout = current_zoom_layout();
		mutate_zoom([&](df::zoom_view_state& state)
		{
			const auto scale = state.effective_scale(zoom_fit_scale());
			state.pan_source({client_delta.X / scale, client_delta.Y / scale}, layout.source_extent,
			                 layout.viewport_extent, zoom_fit_scale());
		});
		mark_zoom_activity();
		_async.invalidate_view(view_invalid::view_layout | view_invalid::view_redraw);
	}

	void pan_zoom_to_horizontal_edge(const bool last)
	{
		auto& layout = current_zoom_layout();
		mutate_zoom([&](df::zoom_view_state& state)
		{
			state.pan_source({last ? layout.source_extent.Width : -layout.source_extent.Width, 0.0},
			                 layout.source_extent, layout.viewport_extent, zoom_fit_scale());
		});
		mark_zoom_activity();
		_async.invalidate_view(view_invalid::view_layout | view_invalid::view_redraw);
	}

	void zoom_region(const rectd& region)
	{
		const auto& layout = current_zoom_layout();
		mutate_zoom([&](df::zoom_view_state& state)
		{ state.zoom_region(region, layout.source_extent, layout.viewport_extent, zoom_fit_scale()); });
		mark_zoom_activity();
		_async.invalidate_view(view_invalid::app_layout | view_invalid::view_layout | view_invalid::view_redraw |
		                       view_invalid::controller);
	}

	bool can_zoom() const { return _can_zoom; }

	void toggle_zoom()
	{
		if (current_zoom_state().is_fit()) zoom(true);
		else zoom(false);
	}

	void toggle_zoom_fit()
	{
		mutate_zoom([](df::zoom_view_state& state) { state.toggle_fit(); });
		mark_zoom_activity();
		_async.invalidate_view(view_invalid::app_layout | view_invalid::view_layout | view_invalid::view_redraw |
		                       view_invalid::controller);
	}

	// docs/design.md#another-screen: the other screen zooms a picture as the window does - the same ladder, anchors
	// and pan - on a scale and centre of its own, so each shows its own part of the picture, and each marks on its
	// picture what the other shows of it. The anchors and deltas are in the other screen's pixels.
	const df::zoom_view_state& other_zoom_state() const noexcept { return _common._other_zoom; }

	double other_zoom_fit_scale() const
	{
		return df::zoom_view_state::fit_scale(_other_zoom_layout.source_extent, _other_zoom_layout.viewport_extent,
		                                      setting.scale_up);
	}

	// Whether the other screen shows one picture it can zoom, as last laid out.
	bool other_screen_zooms() const
	{
		const auto& layout = _other_zoom_layout;
		return _can_zoom && _is_one && layout.viewport_extent.Width > 0.0 && layout.viewport_extent.Height > 0.0 &&
		       layout.source_extent.Width > 0.0 && layout.source_extent.Height > 0.0;
	}

	bool other_zoom_magnified() const
	{
		return other_screen_zooms() && _common._other_zoom.is_magnified(other_zoom_fit_scale());
	}

	// Where the other screen's picture goes in a viewport of that extent at origin, as zoom_layout lays out the
	// window's.
	df::zoom_geometry other_zoom_layout(const sized source, const sized viewport, const pointd origin)
	{
		_other_zoom_layout.source_extent = source;
		_other_zoom_layout.viewport_extent = viewport;
		_other_zoom_layout.viewport_origin = origin;
		_common._other_zoom.update_source(source, other_zoom_fit_scale());
		return _common._other_zoom.geometry(source, viewport, other_zoom_fit_scale());
	}

	// The other screen shows no picture to zoom.
	void end_other_zoom_layout() { _other_zoom_layout = {}; }

	void step_other_zoom(const int direction, const pointd anchor)
	{
		if (!other_screen_zooms() || direction == 0) return;
		const auto& layout = _other_zoom_layout;
		_common._other_zoom.step(direction, other_zoom_fit_scale(), layout.source_extent, layout.viewport_extent,
		                         anchor);
		other_zoom_changed();
	}

	// Fit, from a picture magnified; otherwise 100% about anchor, or the step past Fit where Fit is 100% already.
	void toggle_other_zoom(const pointd anchor)
	{
		if (!other_screen_zooms()) return;
		auto& zoom = _common._other_zoom;
		const auto& layout = _other_zoom_layout;
		const auto fit = other_zoom_fit_scale();
		if (zoom.is_magnified(fit)) zoom.fit();
		else if (fit < 1.0)
			zoom.set_anchored(1.0, zoom.effective_scale(fit), layout.source_extent, layout.viewport_extent, anchor);
		else zoom.step(1, fit, layout.source_extent, layout.viewport_extent, anchor);
		other_zoom_changed();
	}

	// A press held on the other screen's fitted picture looks at it at 100% about the pointer, as inspect zoom does
	// in the window; its centre then follows the pointer across the screen.
	void inspect_other_at(const pointd anchor)
	{
		if (!other_screen_zooms()) return;
		auto& zoom = _common._other_zoom;
		const auto& layout = _other_zoom_layout;
		const auto fit = other_zoom_fit_scale();
		zoom.set_anchored(fit < 1.0 ? 1.0 : fit * 2.0, zoom.effective_scale(fit), layout.source_extent,
		                  layout.viewport_extent, anchor);
		other_zoom_changed();
	}

	void other_zoom_center(const pointd local)
	{
		const auto& layout = _other_zoom_layout;
		if (!other_screen_zooms()) return;
		_common._other_zoom.set_center(df::zoom_view_state::navigator_center(local, layout.viewport_extent));
		other_zoom_changed();
	}

	// Moves what the other screen shows by a drag of delta across it, from where the drag began.
	void pan_other_zoom(const pointd delta, const df::zoom_view_state& start)
	{
		if (!other_screen_zooms()) return;
		const auto scale = start.effective_scale(other_zoom_fit_scale());
		move_other_shown({-delta.X / scale, -delta.Y / scale}, start);
	}

	// Moves what the other screen shows by delta in the picture's own pixels, from where a drag began: dragging the
	// frame the window draws round it.
	void move_other_shown(const pointd source_delta, const df::zoom_view_state& start)
	{
		if (!other_screen_zooms()) return;
		const auto& layout = _other_zoom_layout;
		auto& zoom = _common._other_zoom;
		zoom = start;
		zoom.pan_source(source_delta, layout.source_extent, layout.viewport_extent, other_zoom_fit_scale());
		other_zoom_changed();
	}

	void restore_other_zoom(const df::zoom_view_state& state)
	{
		_common._other_zoom = state;
		other_zoom_changed();
	}

	// What of the picture a viewport shows at a zoom, in source pixels; empty where it shows all of it.
	static rectd shown_source(const df::zoom_view_state& zoom, const zoom_layout_state& layout, const double fit)
	{
		const auto source = layout.source_extent;
		const auto viewport = layout.viewport_extent;
		if (source.Width <= 0.0 || source.Height <= 0.0 || viewport.Width <= 0.0 || viewport.Height <= 0.0) return {};
		const auto destination = zoom.geometry(source, viewport, fit).destination;
		const auto shown = df::client_rect_to_source({0.0, 0.0, viewport.Width, viewport.Height}, destination, source);
		if (shown.Width >= source.Width - 1.0 && shown.Height >= source.Height - 1.0) return {};
		return shown;
	}

	// What the other screen shows of the picture, where it is less than all of it: the window marks it.
	rectd other_shown_source() const
	{
		return other_screen_zooms() ? shown_source(_common._other_zoom, _other_zoom_layout, other_zoom_fit_scale())
		                            : rectd{};
	}

	// What the window shows of the picture, where it is less than all of it: the other screen marks it. A projection
	// shows no rectangle of it.
	rectd window_shown_source() const
	{
		if (!_can_zoom || !_is_one || is_panorama_projected()) return {};
		return shown_source(current_zoom_state(), current_zoom_layout(), zoom_fit_scale());
	}

	// The window and the other screen draw again: each marks what the other shows.
	void other_zoom_changed()
	{
		mark_zoom_activity();
		_async.invalidate_view(view_invalid::view_redraw);
	}

	bool player_has_video() const { return _player_media_info.has_video; }

	bool can_play_media() const { return (_player_media_info.has_video || _player_media_info.has_audio) && _session; }

	// docs/design.md#keyboard: whether , and . and the wheel over the scrubber can jump through what this display plays
	// - one video or sound file whose length is known, its session open - and where a number of Playback's steps from
	// where it plays now take it, back where negative, kept to its timeline.
	bool can_seek_steps() const { return _is_one && can_play_media() && media_end() > media_start(); }

	double seek_steps_target(const int steps, const double time_now) const
	{
		const auto start = media_start();
		return std::clamp(playback_position(time_now) + steps * static_cast<double>(setting.seek_step), start,
		                  std::max(start, media_end()));
	}

	bool is_playing_media() const
	{
		return (_player_media_info.has_video || _player_media_info.has_audio) && _session && _session->is_playing();
	}

	// A Commodore 64 is starting or running here: the display presents every frame, and the screen stays
	// awake. One that failed to start shows only why, and holds neither.
	bool is_running_c64() const
	{
		if (!_c64) return false;
		const auto status = _c64->state();
		return status == lib64::host::session::status::starting || status == lib64::host::session::status::running;
	}

	bool is_playing() const { return _common._is_slideshow || is_playing_media(); }

	bool is_slideshow() const { return _common._is_slideshow; }

	bool is_playing_slideshow() const { return _common._is_slideshow && (!_session || !_session->is_playing()); }

	void stop_slideshow()
	{
		if (_common._is_slideshow)
		{
			_common._is_slideshow = false;
			_next_photo_tick = 0;
			// command_state too: the slideshow toggle and its related commands read this flag.
			// screen_saver because a photo slideshow is the only thing holding sleep off.
			_async.invalidate_view(view_invalid::view_redraw | view_invalid::command_state |
			                       view_invalid::screen_saver);
		}
	}

	bool display_item_has_trait(const file_traits t) const
	{
		return _is_one && _item1 && _item1->file_type()->has_trait(t);
	}

	int slideshow_pos() const
	{
		return core::mul_div(_next_photo_tick, 1000,
		                     std::max(1, setting.slideshow_delay) * render::default_ticks_per_second);
	}

	// Brings the scrubber's position and time text up to the session. Repaints only while the media controls
	// are shown: hidden, they draw at alpha 0, and the fade that brings them back repaints them current.
	void update_scrubber(const bool controls_shown = true)
	{
		const auto& info = _player_media_info;

		if (info.has_video || info.has_audio)
		{
			auto invalid = false;
			const auto start = info.start;
			const auto end = media_end();
			const auto len = end - start;
			const auto media_pos = _session ? _session->last_frame_time() : 0.0;
			const auto pos = static_cast<int>((media_pos - start) * _scrubber_width / std::max(1.0, len));
			const auto endi = core::round(end);

			// A SID tune's end can move once it is playing, when the scan of it finds where the tune ends.
			if (endi != _last_duration)
			{
				_last_duration = endi;
				_duration = core::format_seconds(endi);
				invalid = true;
			}

			if (pos != _last_scrubber_pos)
			{
				_last_scrubber_pos = pos;
				invalid = true;
			}

			const auto position = core::round(media_pos);

			if (_last_seconds != position)
			{
				_last_seconds = position;
				_time = core::format_seconds(position);
				invalid = true;
			}

			if (invalid && controls_shown)
			{
				_async.invalidate_view(view_invalid::view_redraw | view_invalid::scrubber);
			}
		}
	}

	static sizei compare_preview_max_dim(sizei pane_extent, core::orientation orientation, bool show_rotated);
	void load_compare_preview(int elapsed_numerator, int elapsed_denominator);
	void load_seek_preview(int pos_numerator, int pos_denominator, const std::function<void()>& callback);

	void preview_loaded()
	{
		update_scrubber();
		_async.invalidate_view(view_invalid::view_redraw | view_invalid::tooltip);
	}

	bool is_multi() const { return _is_multi; }

	// Steps the picture's fades by the part of the way one frame closes (ui::animation_step(seconds)).
	bool step(const float part)
	{
		bool invalid = false;
		invalid |= _loading_alpha_animation.step(part);
		invalid |= _selected_texture1 && _selected_texture1->step(part);
		invalid |= _selected_texture2 && _selected_texture2->step(part);
		return invalid;
	}

	void update_av_session(const std::shared_ptr<av_session>& ses);

	// Reads the head of the display item into _selected_item_data, and decodes it into _document, off
	// the UI thread.
	void load_selected_item_data();
	// False when a teardown or a newer open has taken the display since; the caller then owns closing
	// the session it was handed.
	bool publish_av_session(const std::shared_ptr<av_session>& ses, uint32_t generation);
	// A player session only reads the container, so a sidecar packet is fetched separately.
	void load_xmp_sidecar();
	// Reads a still's media info - its metadata blocks and Windows' own fields - off the UI thread.
	void scan_media_info();
	// Reads it again if the file has changed since it was last read.
	void refresh_media_info();
	void calc_pixel_difference();
};
