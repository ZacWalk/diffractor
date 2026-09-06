// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Sidebar navigation panel. Contains collection overview charts, folder list,
// favorite searches, tags, ratings, labels, and drive information displays, and the commands a
// right-click on one of its rows offers. Also holds the application logo lockup shared by the top bar
// and the About box.
//
// The sidebar is a projection of the index, so what it costs to refresh depends entirely on which
// part of it the change actually touched. Everything used to arrive through one flag that meant
// "rebuild all of it", which put an index query per row and a volume enumeration behind events that
// had changed neither. The work is separated into four tiers, each with its own invalidation:
//
//   view_invalid::sidebar         structure - which rows exist. Rebuilds every element, so it is
//                                 earned only by a change to the collection roots, the saved
//                                 searches, the tag vocabulary or the sidebar's own settings.
//   sidebar_file_types_and_dates  projection - the type and history charts, read straight from the
//                                 index histograms. No queries, no element churn.
//   sidebar_counts                the per-row sums. Read from the search index in one pass when it
//                                 can answer, otherwise one index query per row, so it never rides
//                                 along with a structural rebuild it did not need.
//   sidebar_drives                volume enumeration, which blocks on unreachable network mappings.
//
// Two rules follow from that split, and both are load-bearing:
//
// Counts are not attempted before the index reports is_init_complete. Every query would answer zero
// for a collection that is not empty, the answer is discarded at draw time, and the pass spends its
// time contending for the index locks with the thread still building the index. Rows show the
// loading affordance until the answer can be real; each index phase that completes asks again.
//
// Changing the chrome above the rows must not rebuild the rows. compose_elements() exists so that
// showing or hiding one element - the indexing progress control appears and disappears on every
// index run - costs a list splice rather than recreating every element, its text layout and its sum.

#pragma once
#include "libdesktop/ui/charts.h"
#include "ui_controls.h"
#include "ui_globe.h"
#include "ui_plasma.h"
#include "model_explore.h"
#include "model_faces_search.h"
#include "app_util.h"
#include "view_faces.h"

static std::string format_total_text(const core::count_and_size total, const bool multi_line)
{
	std::string result;

	if (total.count > 0)
	{
		result = core::format_count(total.count);
	}

	if (multi_line)
	{
		if (!total.size.is_empty())
		{
			result += "\n";
			result += platform::format_size(total.size);
		}
	}

	return result;
}

struct text_layout_state
{
	render::text_layout_ptr tf;
	std::string text;
	render::font_face font = render::font_face::dialog;
	render::text_style style = render::text_style::multiline;
	std::string _built_text; // the value of `text` that tf was last built from

	void lazy_load(render::measure_context& mc)
	{
		// Rebuild when tf is missing OR when `text` was reassigned directly (e.g. a
		// language change re-populates a reused item and updates .text without going
		// through the text-taking overload). Without this the stale glyph layout would
		// keep rendering the previous language until restart.
		if (!tf || _built_text != text)
		{
			tf = mc.create_text_layout(font);
			tf->update(text, style);
			_built_text = text;
		}
	}

	void lazy_load(render::measure_context& mc, const std::string& text_in, const render::text_style style_in,
	               const render::font_face font_in = render::font_face::dialog)
	{
		const auto need_create = tf == nullptr || text != text_in || font != font_in || style != style_in;

		if (need_create)
		{
			text = text_in;
			style = style_in;
			font = font_in;
			tf = mc.create_text_layout(font);
			tf->update(text, style);
			_built_text = text;
		}
	}

	bool is_empty() const { return text.empty(); }

	void dpi_changed() { tf.reset(); }
};

struct sidebar_tooltip_thumbnail
{
	core::file_path path;
	df::item_element_ptr item;
	bool requested = false;

	void add(const view_hover_element& hover, const view_state& state, const core::file_path& representative_path)
	{
		if (representative_path.is_empty()) return;
		if (path != representative_path)
		{
			path = representative_path;
			item.reset();
			requested = false;
		}

		if (!item)
		{
			const auto indexed = state.item_index.find_item(path);
			if (indexed.ft) item = std::make_shared<df::item_element>(path, indexed);
		}
		if (!item) return;

		const auto surface = item->thumbnail_surface();
		if (is_valid(surface))
		{
			hover.elements->add(
				std::make_unique<surface_element>(surface, 160, flex_item::center | flex_item::new_line));
		}
		else if (is_valid(item->thumbnail()))
		{
			item->stage_thumbnail_surface(state._async, false, true);
		}
		else if (!requested)
		{
			requested = true;
			state.item_index.queue_load_thumbnail(item);
		}
	}
};

class sidebar_element final : public view_element
{
public:
	view_state& _state;

	mutable text_layout_state icon_layout;
	mutable text_layout_state title_layout;
	mutable text_layout_state total_layout;

	icon_index icon = icon_index::none;
	icon_index tooltip_icon = icon_index::none;
	std::string tooltip_text;
	std::string key;
	df::search_t search;
	std::function<df::file_group_histogram(view_state& s, core::cancel_token token)> calc_sum;
	df::file_group_histogram summary;
	// Distinguishes "not counted yet" from "counted, and the answer is none" - both render blank.
	bool summary_known = false;
	// calc_sum reads a summary the index already holds rather than searching, so a structural rebuild
	// may ask it when the search index cannot answer.
	bool sum_is_cheap = false;
	// How many of the items the view shows this row's search keeps, when the search index could say.
	std::optional<uint64_t> scoped_count;
	core::color32 clr = 0;
	int icon_repeat = 1;
	mutable sidebar_tooltip_thumbnail _tooltip_thumbnail;
	explicit sidebar_element(view_state& state) noexcept :
		view_element(view_element_style::has_tooltip | view_element_style::can_invoke), _state(state)
	{
	}

	// A counted-but-empty row stays blank rather than showing a zero, so the sidebar does not become a
	// column of noughts on a search that simply matches nothing.
	std::string summary_text() const
	{
		if (!summary_known) return std::string(tt.loading.sv());
		return format_total_text(summary.total_items(), false);
	}

	void render(render::draw_context& dc, const pointi element_offset) const override
	{
		const auto logical_bounds = bounds.offset(element_offset);
		render_background(dc, element_offset);

		const auto draw_clr = clr ? core::color(core::average(clr, dc.colors.foreground), dc.colors.alpha)
		                          : core::color(dc.colors.foreground, dc.colors.alpha);
		const auto has_text = !title_layout.is_empty();
		const auto has_image = icon != icon_index::none;

		auto x = logical_bounds.left;

		if (has_image)
		{
			const auto cx = dc.icon_cxy * icon_repeat;

			auto r = logical_bounds;
			r.left = x;
			r.right = x + cx;

			icon_layout.lazy_load(dc, icon_to_utf8(icon, icon_repeat), render::text_style::single_line_center,
			                      render::font_face::icons);
			dc.draw_text(icon_layout.tf, r, draw_clr, {});
			x += cx + dc.padding1;
		}

		auto text_bounds = logical_bounds;
		text_bounds.left = x;

		const auto total_text = summary_text();

		if (!core::is_empty(total_text))
		{
			total_layout.lazy_load(dc, total_text, render::text_style::single_line_far);
			const auto sum_text_extent = total_layout.tf->measure_text(text_bounds.width());
			dc.draw_text(total_layout.tf, text_bounds, draw_clr, {});
			text_bounds.right = text_bounds.right - sum_text_extent.cx;
		}

		if (has_text)
		{
			title_layout.lazy_load(dc);
			dc.draw_text(title_layout.tf, text_bounds, draw_clr, {});
		}
	}

	sizei measure(render::measure_context& mc, const int width_limit) const override
	{
		auto cy = mc.text_line_height(render::font_face::dialog);
		auto cx = width_limit;
		const auto total_text = summary_text();

		if (icon != icon_index::none)
		{
			cx -= mc.icon_cxy + mc.padding1;
		}

		if (!core::is_empty(total_text))
		{
			total_layout.lazy_load(mc, total_text, render::text_style::single_line_far);
			const auto sum_text_extent = total_layout.tf->measure_text(cx);
			cx -= sum_text_extent.cx;
		}

		if (!title_layout.is_empty())
		{
			title_layout.lazy_load(mc);
			const auto text_extent = title_layout.tf->measure_text(cx);
			cy = std::max(cy, text_extent.cy);
		}

		return {width_limit, cy};
	}

	view_controller_ptr controller_from_location(ui::element_host& host, const pointi loc, const pointi element_offset,
	                                             hit_test_context& ctx) override
	{
		return default_controller_from_location(*this, host, loc, element_offset, ctx);
	}

	void tooltip(view_hover_element& result, const pointi /*loc*/, const pointi element_offset) const override
	{
		result.active_delay = bubble_delay::sidebar_entry;
		if (title_layout.is_empty())
		{
			result.elements->add(make_icon_element(tooltip_icon, icon_repeat, flex_item::line_break));
		}
		else
		{
			result.elements->add(make_icon_element(tooltip_icon, icon_repeat, flex_item::no_break));
			result.elements->add(std::make_unique<text_element>(title_layout.text, render::font_face::title,
			                                                    render::text_style::multiline, flex_item::line_break));
		}

		_tooltip_thumbnail.add(result, _state, summary.representative_path);

		if (core::is_empty(tooltip_text))
		{
			result.elements->add(std::make_unique<text_element>(search.text(), render::font_face::dialog,
			                                                    render::text_style::multiline, flex_item::new_line));
		}
		else
		{
			result.elements->add(std::make_unique<text_element>(tooltip_text, render::font_face::dialog,
			                                                    render::text_style::multiline, flex_item::new_line));
		}

		result.elements->add(std::make_unique<summary_control>(summary, flex_item::new_line));

		if (scoped_count)
		{
			result.elements->add(std::make_unique<text_element>(format_plural_text(tt.sidebar_kept_fmt,
			                                                                       static_cast<int64_t>(*scoped_count)),
			                                                    render::font_face::dialog,
			                                                    render::text_style::multiline, flex_item::new_line));
		}

		result.active_bounds = result.window_bounds = bounds.offset(element_offset);
		result.horizontal = true;
	}

	void dispatch_event(const view_element_event& event) override
	{
		if (event.type == view_element_event_type::invoke)
		{
			_state.open(event.host, search, {});
		}
		else if (event.type == view_element_event_type::dpi_changed)
		{
			icon_layout.dpi_changed();
			title_layout.dpi_changed();
			total_layout.dpi_changed();
		}
	}
};

class sidebar_drive_element final : public view_element
{
public:
	mutable text_layout_state icon_layout;
	mutable text_layout_state title_layout;
	mutable text_layout_state total_layout;

	view_state& _state;
	icon_index icon = icon_index::none;
	platform::drive_t _drive;
	const int _graph_height = 8;

	explicit sidebar_drive_element(view_state& state, const platform::drive_t& d) noexcept :
		view_element(view_element_style::has_tooltip | view_element_style::can_invoke), _state(state), _drive(d)
	{
		if (!core::is_empty(_drive.vol_name))
		{
			title_layout.text = std::format("{} ({})", _drive.name, _drive.vol_name);
		}
		else
		{
			title_layout.text = _drive.name;
		}

		icon = drive_icon(_drive.type);
	}

	void render(render::draw_context& dc, const pointi element_offset) const override
	{
		const auto logical_bounds = bounds.offset(element_offset);
		render_background(dc, element_offset);

		const auto pad1 = core::round(1 * dc.scale_factor);
		const auto graph_height = core::round(_graph_height * dc.scale_factor);
		const auto has_image = icon != icon_index::none;
		const auto draw_clr = core::color(dc.colors.foreground, dc.colors.alpha);

		auto x = logical_bounds.left;

		if (has_image)
		{
			auto r = logical_bounds;
			r.right = r.left + dc.icon_cxy;
			r.bottom -= graph_height;
			icon_layout.lazy_load(dc, icon_to_utf8(icon), render::text_style::single_line_center,
			                      render::font_face::icons);
			dc.draw_text(icon_layout.tf, r, draw_clr, {});
			x += dc.icon_cxy + dc.padding1;
		}

		auto text_bounds = logical_bounds;
		text_bounds.left = x;
		text_bounds.bottom -= graph_height + dc.padding1;

		auto graph_bounds = logical_bounds;
		graph_bounds.top = text_bounds.bottom + dc.padding1;

		dc.draw_rect(graph_bounds, core::color(ui::style::colors.sidebar_background, draw_clr.a).scale(1.22f));

		// Capacity is zero for a drive with no media inserted; there is no usage to plot.
		if (!_drive.capacity.is_empty())
		{
			auto used_bounds = graph_bounds.inflate(-pad1);
			used_bounds.right = used_bounds.left +
			                    static_cast<int>(core::mul_div(static_cast<int64_t>(used_bounds.width()),
			                                                   static_cast<int64_t>(_drive.used.to_int64()),
			                                                   static_cast<int64_t>(_drive.capacity.to_int64())));

			dc.draw_rect(used_bounds, core::color(core::average(ui::style::colors.sidebar_background,
			                                                    ui::style::colors.important_background),
			                                      draw_clr.a));
		}

		const auto total_text = std::format("{}|{}", platform::format_size(_drive.used),
		                                    platform::format_size(_drive.capacity));

		if (!core::is_empty(total_text))
		{
			total_layout.lazy_load(dc, total_text, render::text_style::single_line_far);
			const auto sum_text_extent = total_layout.tf->measure_text(text_bounds.width());
			dc.draw_text(total_layout.tf, text_bounds, draw_clr, {});
			text_bounds.right = text_bounds.right - sum_text_extent.cx;
		}

		title_layout.lazy_load(dc, _drive.name, render::text_style::single_line);
		dc.draw_text(title_layout.tf, text_bounds, draw_clr, {});
	}

	sizei measure(render::measure_context& mc, const int width_limit) const override
	{
		const auto cy = mc.text_line_height(render::font_face::dialog);
		const auto graph_height = core::round(_graph_height * mc.scale_factor);
		return {width_limit, cy + graph_height + mc.padding1};
	}

	view_controller_ptr controller_from_location(ui::element_host& host, const pointi loc, const pointi element_offset,
	                                             hit_test_context& ctx) override
	{
		return default_controller_from_location(*this, host, loc, element_offset, ctx);
	}

	void tooltip(view_hover_element& result, const pointi /*loc*/, const pointi element_offset) const override
	{
		result.active_delay = bubble_delay::sidebar_entry;
		result.elements->add(make_icon_element(icon, flex_item::no_break));
		result.elements->add(std::make_unique<text_element>(_drive.name, render::font_face::title,
		                                                    render::text_style::multiline, flex_item::line_break));

		auto table = std::make_unique<ui::table_element>(flex_item::center);

		if (!core::is_empty(_drive.vol_name))
		{
			table->add(tt.disk_label, _drive.vol_name);
		}

		table->add(tt.disk_capacity, platform::format_size(_drive.capacity));
		table->add(tt_prep(tt.disk_free), platform::format_size(_drive.free));
		table->add(tt.disk_used, platform::format_size(_drive.used));
		table->add(tt.disk_system, _drive.file_system);

		result.elements->add(std::move(table));

		result.active_bounds = result.window_bounds = bounds.offset(element_offset);
		result.horizontal = true;
	}

	void dispatch_event(const view_element_event& event) override
	{
		if (event.type == view_element_event_type::invoke)
		{
			_state.open(event.host, _drive.name);
		}
		else if (event.type == view_element_event_type::dpi_changed)
		{
			icon_layout.dpi_changed();
			title_layout.dpi_changed();
			total_layout.dpi_changed();
		}
	}
};

// A heading between groups of favourite searches: a rule, and the name of the group it starts, read as text where
// the window is described. It is not a search, so it opens nothing, counts nothing and the keyboard passes over it;
// one with no name is the rule alone.
class sidebar_heading_element final : public ui::text_element_base
{
public:
	explicit sidebar_heading_element(const std::string_view title) : text_element_base(title, flex_item::stretch)
	{
		_text_style = render::text_style::single_line;
		update_measure_behavior();
	}

	const std::string& title() const { return text(); }

	void render(render::draw_context& dc, const pointi element_offset) const override
	{
		const auto logical_bounds = bounds.offset(element_offset);
		const auto line_height = core::round(1.1 * dc.scale_factor);
		const auto rule_top = logical_bounds.top + (dc.padding2 - line_height) / 2;
		dc.draw_rect({logical_bounds.left, rule_top, logical_bounds.right, rule_top + line_height},
		             core::color(0x000000, dc.colors.alpha / 4.44f));

		if (_text.empty()) return;

		auto text_bounds = logical_bounds;
		text_bounds.top += dc.padding2;
		if (const auto& tl = text_layout(dc))
			dc.draw_text(tl, text_bounds, core::color(dc.colors.foreground, dc.colors.alpha * 0.65f), {});
	}

	sizei measure(render::measure_context& mc, const int width_limit) const override
	{
		const auto rule = mc.padding2;
		return {width_limit, _text.empty() ? rule : rule + mc.text_line_height(render::font_face::dialog)};
	}
};

using search_item_ptr = std::unique_ptr<sidebar_element>;
using drive_item_ptr = std::unique_ptr<sidebar_drive_element>;
// Values only. The sidebar is rebuilt on a worker while the UI thread is still rendering the
// current elements, so the worker must never see a pointer to a live element. It carries the
// last known summary per key so a rebuilt row can show a count before its own sum is computed.
// A rebuild recreates every element, so the counts already earned are carried across it. The known
// flag travels with them: dropping it would flash "loading" over rows whose answer had not changed.
struct sidebar_summary
{
	df::file_group_histogram counts;
	bool known = false;
};

using search_items_by_key_t = core::hash_map<std::string, sidebar_summary, core::ihash, core::ieq>;

inline bool should_publish_sidebar_structural_request(const uint64_t current_request, const uint64_t packet_request)
{
	return current_request == packet_request;
}

class search_item_factory
{
public:
	struct sidebar_config_snapshot
	{
		std::vector<favorite_search> favorite_searches;
		settings_t::sidebar_t sidebar;
		std::string favorite_tags;
	};

	// The favourite searches as the sidebar lists them: the rows (non-owning pointers into elements),
	// which are counted, and in order the elements that show them with the headings between them.
	struct favorite_items
	{
		std::vector<sidebar_element*> rows;
		std::vector<view_element_ptr> elements;
	};

	static std::vector<drive_item_ptr> create_drive_items(view_state& s, const platform::drives& drives)
	{
		std::vector<drive_item_ptr> results;

		for (const auto& d : drives)
		{
			results.emplace_back(std::make_unique<sidebar_drive_element>(s, d));
		}

		return results;
	}

	// A favourite without a title or a search shows nothing, as it never has.
	favorite_items create_search_items(view_state& s, const search_items_by_key_t& existing,
	                                   const sidebar_config_snapshot& config) const
	{
		favorite_items results;

		for (const auto& favorite : config.favorite_searches)
		{
			if (favorite.heading)
			{
				results.elements.emplace_back(
					std::make_unique<sidebar_heading_element>(tt.translate_text(favorite.title)));
			}
			else if (!favorite.title.empty() && !favorite.path.empty())
			{
				auto search = df::search_t::parse(favorite.path);
				auto item = create_or_find_item(s, existing, "s:"s + favorite.path);

				item->tooltip_icon = item->icon = search.has_selector() ? icon_index::folder : icon_index::search;
				item->title_layout.text = tt.translate_text(favorite.title);
				item->search = search;
				item->calc_sum = [search](const view_state& s, const core::cancel_token& token)
				{
					return s.item_index.count_matches(search, token);
				};
				results.rows.emplace_back(item.get());
				results.elements.emplace_back(std::move(item));
			}
		}

		// Duplicates is no favourite, so a rule keeps it out of the last group a heading started.
		if (std::ranges::any_of(config.favorite_searches, &favorite_search::heading))
			results.elements.emplace_back(std::make_unique<divider_element>());

		auto duplicates = create_item(s, existing, "@duplicates"s, icon_index::compare, tt.duplicates,
		                              tt.duplicates_tooltip, 0);
		results.rows.emplace_back(duplicates.get());
		results.elements.emplace_back(std::move(duplicates));

		return results;
	}

	void compact_summary(index_state::distinct_results& summary) const
	{
		std::ranges::sort(summary, [](auto&& left, auto&& right) { return core::icmp(left.first, right.first) < 0; });

		auto dst = summary.begin();
		const auto last = summary.end();

		if (dst != last)
		{
			auto i = dst;
			++i;

			while (i != last)
			{
				if (core::icmp(i->first, dst->first) == 0)
				{
					dst->second.add(i->second);
				}
				else
				{
					++dst;
					*dst = std::move(*i);
				}

				++i;
			}

			++dst;

			if (dst != last)
			{
				summary.erase(dst, last);
			}
		}
	}

	std::vector<search_item_ptr> create_tags(view_state& s, const search_items_by_key_t& existing,
	                                         const sidebar_config_snapshot& config) const
	{
		std::vector<search_item_ptr> results;

		index_state::distinct_results tags;

		if (!config.sidebar.show_favorite_tags_only)
		{
			tags = s.item_index.distinct_tags();
		}

		core::split2(config.favorite_tags, true,
		             [&tags](std::string_view part) { tags.emplace_back(part, df::file_group_histogram{}); });

		compact_summary(tags);

		for (const auto& t : tags)
		{
			auto tag = std::string(t.first);
			auto search = df::search_t().with(prop::tag, tag);

			if (!is_empty(tag) && !search.is_empty())
			{
				auto key = std::format("t:{}", tag);
				auto i = create_or_find_item(s, existing, key);

				i->tooltip_icon = icon_index::tag;
				i->title_layout.text = tag;
				i->search = search;
				i->calc_sum = [tag](const view_state& s, core::cancel_token /*token*/)
				{
					return s.item_index.tag_summary(tag);
				};
				i->sum_is_cheap = true;
				i->summary = t.second;
				results.emplace_back(std::move(i));
			}
		}

		return results;
	}

	// docs/faces.md#94-the-sidebars-faces: whom the collection's pictures name, most pictures first, each row
	// listing their pictures.
	std::vector<search_item_ptr> create_people(view_state& s, const search_items_by_key_t& existing) const
	{
		std::vector<search_item_ptr> results;

		for (const auto& [name, counts] : s.item_index.distinct_people())
		{
			auto person = std::string(name);
			auto search = df::search_t().with(prop::person, person);
			if (person.empty() || search.is_empty()) continue;

			auto i = create_or_find_item(s, existing, std::format("p:{}", person));
			i->tooltip_icon = i->icon = icon_index::person;
			i->title_layout.text = person;
			i->search = search;
			i->calc_sum = [person](const view_state& s, core::cancel_token /*token*/)
			{
				return s.item_index.person_summary(person);
			};
			i->sum_is_cheap = true;
			i->summary = counts;
			results.emplace_back(std::move(i));
		}

		return results;
	}

	search_item_ptr create_rating_item(view_state& s, const search_items_by_key_t& existing, const std::string& key,
	                                   const int rating) const
	{
		auto i = create_or_find_item(s, existing, key);
		i->tooltip_icon = i->icon = icon_index::star_solid;
		i->icon_repeat = rating;
		i->search = df::search_t::parse(key);
		i->calc_sum = [rating](const view_state& s, core::cancel_token /*token*/)
		{
			return s.item_index.rating_summary(rating);
		};
		i->sum_is_cheap = true;
		i->summary = s.item_index.rating_summary(rating);
		return i;
	}

	search_item_ptr create_item(view_state& s, const search_items_by_key_t& existing, const std::string& key,
	                            const icon_index icon, const text_t& name, const text_t& tooltip,
	                            const core::color32 clr = 0) const
	{
		auto i = create_or_find_item(s, existing, key);
		i->tooltip_icon = i->icon = icon;
		i->clr = clr;
		i->title_layout.text = name;
		i->tooltip_text = tooltip;
		i->search = df::search_t::parse(key);
		i->calc_sum = [search = i->search](const view_state& s, const core::cancel_token& token)
		{
			return s.item_index.count_matches(search, token);
		};
		return i;
	}

	std::vector<search_item_ptr> create_ratings(view_state& s, const search_items_by_key_t& existing) const
	{
		std::vector<search_item_ptr> results;
		results.emplace_back(create_rating_item(s, existing, "rating:5"s, 5));
		results.emplace_back(create_rating_item(s, existing, "rating:4"s, 4));
		results.emplace_back(create_rating_item(s, existing, "rating:3"s, 3));
		results.emplace_back(create_rating_item(s, existing, "rating:2"s, 2));
		results.emplace_back(create_rating_item(s, existing, "rating:1"s, 1));

		results.emplace_back(create_item(s, existing, "rating:-1"s, icon_index::cancel, tt.command_rate_rejected, {},
		                                 color_rate_rejected));
		return results;
	}

	std::vector<search_item_ptr> create_labels(view_state& s, const search_items_by_key_t& existing) const
	{
		std::vector<search_item_ptr> results;

		auto labels = s.item_index.distinct_labels();
		labels.emplace_back("select", df::file_group_histogram{});
		labels.emplace_back("second", df::file_group_histogram{});
		labels.emplace_back("approved", df::file_group_histogram{});
		labels.emplace_back("review", df::file_group_histogram{});
		labels.emplace_back("to do", df::file_group_histogram{});

		compact_summary(labels);

		for (const auto& lab : labels)
		{
			auto label = std::string(lab.first);
			auto key = std::format("l:{}", label);
			auto search = df::search_t().with(prop::label, label);

			if (!is_empty(label) && !search.is_empty())
			{
				const auto* const def = find_rate_label_def(label);
				auto i = create_or_find_item(s, existing, key);
				i->tooltip_icon = i->icon = def ? def->icon : icon_index::flag;
				i->clr = def ? def->clr : 0;
				i->title_layout.text = prop::format_label(label);
				i->tooltip_text = {};
				i->search = search;
				i->calc_sum = [label](const view_state& s, core::cancel_token /*token*/)
				{
					return s.item_index.label_summary(label);
				};
				i->sum_is_cheap = true;
				i->summary = lab.second;
				results.emplace_back(std::move(i));
			}
		}

		return results;
	}

	static search_item_ptr create_or_find_item(view_state& s, const search_items_by_key_t& existing,
	                                           const std::string& key)
	{
		auto result = std::make_unique<sidebar_element>(s);
		result->key = key;

		const auto found = existing.find(key);
		if (found != existing.end())
		{
			result->summary = found->second.counts;
			result->summary_known = found->second.known;
		}

		return result;
	}

	static void count_row(view_state& s, search_counter& counter, sidebar_element& row, const core::cancel_token& token,
	                      const bool indexed)
	{
		// A favorite scoped to a folder is answered by walking that tree, which waits for the counts pass
		// that follows rather than holding up the rows.
		if (indexed && !row.search.has_selector() && !row.search.has_related())
		{
			row.summary = counter.count(row.search, token);
			row.summary_known = true;
		}
		else if (!indexed && row.sum_is_cheap && row.calc_sum)
		{
			row.summary = row.calc_sum(s, token);
			row.summary_known = true;
		}
	}

	static void count_rows_in_place(view_state& s, search_counter& counter, std::span<sidebar_element* const> rows)
	{
		if (!s.item_index.is_init_complete()) return;

		const core::cancel_token token;
		const auto indexed = counter.is_indexed();

		for (auto* const row : rows)
			if (row) count_row(s, counter, *row, token, indexed);
	}

	// Rows arrive counted, so a rebuild never shows them loading once the index can answer: from the
	// search index, which makes every total what clicking its row finds, or - until the index has been
	// read - from the summaries the cheap rows already hold. A tag or label row that finds nothing leads
	// nowhere and is left out, but only once counts can be trusted.
	static std::vector<search_item_ptr> count_rows(view_state& s, search_counter& counter,
	                                               std::vector<search_item_ptr> rows, const bool hide_empty)
	{
		if (!s.item_index.is_init_complete()) return rows;

		const core::cancel_token token;
		const auto indexed = counter.is_indexed();

		for (const auto& row : rows)
		{
			if (row) count_row(s, counter, *row, token, indexed);
		}

		if (hide_empty)
		{
			std::erase_if(rows, [](const search_item_ptr& row)
			{ return row->summary_known && row->summary.total_items().count == 0; });
		}

		return rows;
	}
};

static int calc_indexing_perc(const index_progress_snapshot& stats)
{
	const auto total = stats.index_item_count;
	const auto processed = stats.index_item_count - stats.index_item_remaining;
	const auto result = core::mul_div(std::clamp(processed, 0, total), 100, total);
	return std::clamp(result, 1, 100);
}

class sidebar_indexing_element final : public view_element
{
	render::font_face _font = render::font_face::title;
	view_state& _s;
	bool _faces;

public:
	sidebar_indexing_element(view_state& s, const view_element_options& style_in, const bool faces = false) noexcept :
		view_element(style_in | view_element_style::can_invoke | view_element_style::has_tooltip |
	                 view_element_style::important),
		_s(s), _faces(faces)
	{
		update_background_color();
	}

	std::string format_text() const
	{
		if (_faces)
		{
			const auto& faces = _s.item_index.faces();
			const auto p = faces.progress();
			const auto pct = p.eligible > 0 ? (100ull * (p.eligible - p.left())) / p.eligible : 0;
			if (faces.is_paused())
				return std::format("{} {}% - {}", tt.indexing_faces, pct, tt.face_search_paused_short);
			return std::format("{} {}%", tt.indexing_faces, pct);
		}
		return std::format("{} {}%", tt.indexing, calc_indexing_perc(_s.item_index.indexing_progress()));
	}

	void render(render::draw_context& dc, const pointi element_offset) const override
	{
		const auto logical_bounds = bounds.offset(element_offset);
		render_background(dc, element_offset);
		const auto clr = core::color(dc.colors.foreground, dc.colors.alpha);
		dc.draw_text(format_text(), logical_bounds, _font, render::text_style::multiline_center, clr, {});
	}

	sizei measure(render::measure_context& mc, const int width_limit) const override
	{
		const auto extent = mc.measure_text(format_text(), _font, render::text_style::multiline_center, width_limit);
		return {width_limit, extent.cy};
	}

	void tooltip(view_hover_element& hover, const pointi /*loc*/, const pointi element_offset) const override
	{
		if (_faces) hover.elements->add(std::make_unique<text_element>(tt.indexing_faces));
		hover.elements->add(std::make_unique<text_element>(_faces ? tt.face_search_local : tt.indexing_message,
		                                                   render::font_face::dialog, render::text_style::multiline,
		                                                   flex_item::line_break));
		hover.elements->add(std::make_unique<text_element>(_faces ? tt.command_faces : tt.options_title));
		add_shortcut_hint(hover, _s.find_command(_faces ? commands::faces : commands::options));

		hover.active_bounds = hover.window_bounds = bounds.offset(element_offset);
		hover.horizontal = true;
	}

	void dispatch_event(const view_element_event& event) override
	{
		if (event.type == view_element_event_type::invoke)
		{
			_s.invoke(_faces ? commands::faces : commands::options);
		}
	}

	view_controller_ptr controller_from_location(ui::element_host& host, const pointi loc, const pointi element_offset,
	                                             hit_test_context& ctx) override
	{
		return default_controller_from_location(*this, host, loc, element_offset, ctx);
	}
};

// docs/faces.md#94-the-sidebars-faces: while face search is off, its faces are one line - the switch that turns it
// on, and the button that opens the Faces view at the line's end.
class sidebar_face_switch final : public view_element, public keyboard_parts_source
{
	view_state& _state;
	mutable int _edge = render::measure_context::base_icon_cxy + render::measure_context::base_padding1;
	mutable int _gap = render::measure_context::base_padding1;
	mutable int _hover = -1;

	// The switch and its words, then the button, a square no taller than the line.
	std::vector<recti> parts(const recti r) const
	{
		const auto edge = std::min(_edge, r.height());
		const auto top = r.top + (r.height() - edge) / 2;
		const recti button(r.right - edge, top, r.right, top + edge);
		return {recti(r.left, r.top, std::max(r.left, button.left - _gap), r.bottom), button};
	}

	int part_at(const pointi loc) const
	{
		const auto all = parts(bounds);
		for (size_t i = 0; i < all.size(); ++i)
			if (all[i].contains(loc)) return static_cast<int>(i);
		return -1;
	}

	void act(const int part, ui::element_host& host) const
	{
		if (part == switch_part) turn_on_face_search(_state, host.owner());
		else if (part == button_part) _state.invoke(commands::faces);
	}

public:
	static constexpr int switch_part = 0;
	static constexpr int button_part = 1;

	explicit sidebar_face_switch(view_state& state) :
		view_element(view_element_style::can_invoke | view_element_style::has_tooltip | flex_item::stretch),
		_state(state)
	{
	}

	sizei measure(render::measure_context& mc, const int width) const override
	{
		_edge = mc.icon_cxy + mc.padding1;
		_gap = mc.padding1;
		const auto text_width = std::max(1, width - mc.icon_cxy * 3 / 2 - mc.padding2 - _gap - _edge);
		const auto text = mc.measure_text(tt.face_scan, render::font_face::dialog, render::text_style::multiline,
		                                  text_width);
		return {width, std::max(mc.icon_cxy, text.cy) + mc.padding1};
	}

	void render(render::draw_context& dc, const pointi offset) const override
	{
		// Only the part under the pointer lights, so pointing at the button does not seem to work the switch. The
		// transparent background still records how far a repaint of the line reaches.
		render_background(dc, offset, {});
		const auto all = parts(bounds);
		const auto area = all[switch_part].offset(offset);
		const auto button = all[button_part].offset(offset);
		if (_hover == switch_part) dc.draw_rounded_rect(area, calc_background_color(dc), dc.padding1);

		const auto height = std::max(4, dc.icon_cxy * 3 / 4);
		const auto top = area.top + (area.height() - height) / 2;
		const auto clr = core::color(dc.colors.foreground, dc.colors.alpha);
		const recti track(area.left, top, area.left + height * 2, top + height);
		dc.draw_rounded_rect(track, core::color(dc.colors.foreground, dc.colors.alpha * 0.3f), height / 2);
		const recti thumb(track.left, top, track.left + height, top + height);
		dc.fill_ellipse(thumb.inflate(-std::max(1, height / 5)), clr);
		dc.draw_text(tt.face_scan, recti(track.right + dc.padding2, area.top, area.right, area.bottom),
		             render::font_face::dialog, render::text_style::multiline, clr, {});

		dc.draw_rounded_rect(button,
		                     core::color(dc.colors.foreground, dc.colors.alpha * (_hover == button_part ? 0.2f : 0.1f)),
		                     dc.padding1);
		xdraw_icon(dc, icon_index::album_artist, button, clr, {});
	}

	void hover(interaction_context& ic) override
	{
		const auto part = ic.loc.x < 0 ? -1 : part_at(ic.loc - ic.element_offset);
		if (part != _hover)
		{
			_hover = part;
			ic.redraw = true;
		}
	}

	void tooltip(view_hover_element& hover, const pointi loc, const pointi offset) const override
	{
		const auto part = part_at(loc - offset);
		if (part < 0) return;

		if (part == button_part)
		{
			hover.elements->add(std::make_unique<text_element>(tt.command_faces));
			add_shortcut_hint(hover, _state.find_command(commands::faces));
		}
		else
		{
			hover.elements->add(std::make_unique<text_element>(tt.face_scan));
			hover.elements->add(std::make_unique<text_element>(tt.face_search_local));
		}

		hover.active_bounds = hover.window_bounds = parts(bounds)[part].offset(offset);
		hover.horizontal = true;
	}

	std::vector<recti> keyboard_parts() const override { return parts(bounds); }

	bool press_keyboard_part(const int index, ui::element_host& host) override
	{
		act(index, host);
		return true;
	}

	void dispatch_event(const view_element_event& event) override
	{
		if (event.type == view_element_event_type::invoke && event.host) act(_hover, *event.host);
	}

	view_controller_ptr controller_from_location(ui::element_host& host, const pointi loc, const pointi offset,
	                                             hit_test_context& ctx) override
	{
		const auto part = part_at(loc - offset);
		if (part < 0) return nullptr;
		const auto b = parts(bounds)[part].offset(offset);
		ctx.confine(b);
		return std::make_unique<clickable_controller>(host, *this, offset, b);
	}
};

// docs/faces.md#94-the-sidebars-faces: one row of people with the most pictures, as many as fit, then
// a button that opens the Faces view. A face searches for its person's pictures; hovering it says who and how many.
class sidebar_face_row final : public view_element, public keyboard_parts_source
{
public:
	struct source
	{
		core::file_path path;
		rectd area;
		// In a video, the frame the face was found in: docs/faces.md#33-videos.
		std::optional<uint32_t> frame_ms;
		std::string name;
		// The pictures the person is confirmed in, and the faces suggested for them.
		uint32_t pictures = 0;
		uint32_t suggested = 0;
		// Clicking the portrait searches for the named person.
		std::string search;
		bool operator==(const source&) const = default;
	};

private:
	struct tile
	{
		core::const_surface_ptr surface;
		mutable render::texture_ptr texture;
	};

	view_state& _state;
	std::vector<source> _sources;
	std::vector<tile> _tiles;
	uint64_t _generation = 0;
	mutable int _hover = -1;

	int edge_of(const int width) const { return std::clamp(width / 6, 1, core::round(44 * _scale)); }

	// How many faces fit beside the button.
	int shown_count(const recti r, const int gap) const
	{
		const auto edge = r.height();
		const auto room = r.width() - edge - gap;
		return std::clamp((room + gap) / std::max(1, edge + gap), 0, static_cast<int>(_sources.size()));
	}

	std::vector<recti> parts(const recti r, const int gap) const
	{
		std::vector<recti> result;
		const auto edge = r.height();
		const auto count = shown_count(r, gap);
		result.reserve(static_cast<size_t>(count) + 1);
		for (auto i = 0; i < count; ++i)
			result.emplace_back(r.left + i * (edge + gap), r.top, r.left + i * (edge + gap) + edge, r.bottom);
		result.emplace_back(r.right - edge, r.top, r.right, r.bottom);
		return result;
	}

	int part_at(const pointi loc, const int gap) const
	{
		const auto all = parts(bounds, gap);
		for (size_t i = 0; i < all.size(); ++i)
			if (all[i].contains(loc)) return static_cast<int>(i);
		return -1;
	}

	bool is_button(const int part) const { return part >= 0 && part == shown_count(bounds, _gap); }

	void act(const int part, ui::element_host& host) const
	{
		if (part < 0) return;
		if (is_button(part)) _state.invoke(commands::faces);
		else if (part < static_cast<int>(_sources.size()))
			_state.open(&host, df::search_t::parse(_sources[part].search), {});
	}

	mutable double _scale = 1.0;
	mutable int _gap = 4;
	// Tiles cut on a worker come back to the row only while it lives.
	platform::ui_scope _scope;

public:
	static constexpr size_t capacity = 12;

	explicit sidebar_face_row(view_state& state) :
		view_element(view_element_style::can_invoke | view_element_style::has_tooltip | flex_item::stretch),
		_state(state)
	{
	}

	const std::vector<source>& sources() const { return _sources; }

	void populate(std::vector<source> sources)
	{
		if (sources == _sources) return;

		// A tile is the same face whatever count or name it shows: the row is cut again only for faces new to it, not
		// each time face search counts again.
		const auto same_faces = std::ranges::equal(sources, _sources, [](const source& a, const source& b)
		{ return a.path == b.path && a.area == b.area && a.frame_ms == b.frame_ms; });
		_sources = std::move(sources);
		_state.invalidate_view(view_invalid::controller | view_invalid::view_redraw);
		if (same_faces) return;

		_tiles.assign(_sources.size(), {});
		const auto generation = ++_generation;
		if (_sources.empty()) return;

		auto show = _scope.guard([this, generation](std::vector<tile> tiles)
		{
			if (_generation != generation) return;
			_tiles = std::move(tiles);
			_state.invalidate_view(view_invalid::view_redraw);
		});

		_state.queue_async(async_queue::thumbnail_decode,
		                   [show = std::move(show), &state = _state, sources = _sources, function = __FUNCTION__]
		{
			constexpr auto edge = 112;
			std::vector<tile> tiles(sources.size());
			files ff;

			for (size_t i = 0; i < sources.size() && !platform::is_closing(); ++i)
			{
				const auto& s = sources[i];
				const auto item = state.item_index.find_item(s.path);
				const auto from_video = s.frame_ms.has_value();
				if (!item.ft || (item.ft->group != &file_group::photo && !from_video) || s.area.Width <= 0.0) continue;

				try
				{
					const auto scale = std::max(s.area.Width, s.area.Height) * 1.6;
					const auto bound = static_cast<int>(std::clamp(std::ceil(edge / scale), static_cast<double>(edge),
					                                               static_cast<double>(faces::defaults().decode_edge)));
					tiles[i].surface = faces::cut_tile(faces::decode_face_source(ff, s.path, item.ft, from_video,
					                                                             s.frame_ms.value_or(0),
					                                                             {bound, bound}),
					                                   s.area, edge);
				}
				catch (const std::exception& e)
				{
					core::log(function, e.what());
				}
			}

			state.queue_ui([show, tiles = std::move(tiles)]() mutable { show(std::move(tiles)); });
		});
	}

	sizei measure(render::measure_context& mc, const int width) const override
	{
		_scale = mc.scale_factor;
		_gap = mc.padding1;
		return {width, edge_of(width)};
	}

	void render(render::draw_context& dc, const pointi offset) const override
	{
		render_background(dc, offset);
		const auto all = parts(bounds, _gap);
		const auto radius = dc.padding1;
		const auto dim = core::color(dc.colors.foreground, dc.colors.alpha * 0.6f);

		for (size_t i = 0; i < all.size(); ++i)
		{
			const auto square = all[i].offset(offset);
			const auto hover = static_cast<int>(i) == _hover;

			if (is_button(static_cast<int>(i)))
			{
				dc.draw_rounded_rect(square, core::color(dc.colors.foreground, dc.colors.alpha * (hover ? 0.2f : 0.1f)),
				                     radius);
				xdraw_icon(dc, icon_index::album_artist, square, core::color(dc.colors.foreground, dc.colors.alpha),
				           {});
				continue;
			}

			const auto& t = _tiles[i];
			if (t.surface && !t.texture)
			{
				t.texture = dc.create_texture();
				if (t.texture && t.texture->update(t.surface) == render::texture_update_result::failed)
					t.texture.reset();
			}

			if (t.texture)
			{
				dc.draw_texture(t.texture, square, recti(t.surface->dimensions()), dc.colors.alpha,
				                render::texture_sampler::bilinear, static_cast<float>(radius));
			}
			else
			{
				xdraw_icon(dc, icon_index::person, square, dim, {});
			}

			if (hover)
			{
				const auto ring = std::max(1, core::round(2 * dc.scale_factor));
				const auto clr = core::color(dc.colors.foreground, dc.colors.alpha * 0.8f);
				dc.draw_border(square, square.inflate(ring), clr, clr);
			}
		}
	}

	void hover(interaction_context& ic) override
	{
		const auto part = ic.loc.x < 0 ? -1 : part_at(ic.loc - ic.element_offset, _gap);
		if (part != _hover)
		{
			_hover = part;
			ic.redraw = true;
		}
	}

	void tooltip(view_hover_element& hover, const pointi loc, const pointi offset) const override
	{
		const auto part = part_at(loc - offset, _gap);
		const auto all = parts(bounds, _gap);

		if (part < 0) return;
		if (is_button(part))
		{
			hover.elements->add(std::make_unique<text_element>(tt.command_faces));
			add_shortcut_hint(hover, _state.find_command(commands::faces));
			hover.active_bounds = hover.window_bounds = all[part].offset(offset);
			hover.horizontal = true;
			return;
		}

		const auto& s = _sources[part];
		hover.active_delay = bubble_delay::immediate;
		hover.elements->add(std::make_unique<text_element>(s.name.empty() ? std::string(tt.unknown) : s.name,
		                                                   render::font_face::title, render::text_style::multiline,
		                                                   flex_item::line_break));
		if (_tiles[part].surface)
		{
			hover.elements->add(
				std::make_unique<surface_element>(_tiles[part].surface, 112, flex_item::center | flex_item::new_line));
		}
		auto pictures = format_plural_text(tt.faces_pictures_fmt, static_cast<int64_t>(s.pictures));
		if (s.suggested)
			pictures = std::format("{} \u00b7 {}", pictures,
			                       format_plural_text(tt.faces_suggested_count_fmt, static_cast<int64_t>(s.suggested)));
		hover.elements->add(std::make_unique<text_element>(pictures, render::font_face::dialog,
		                                                   render::text_style::multiline, flex_item::new_line));
		hover.elements->add(std::make_unique<action_element>(tt.faces_click_to_search));
		hover.active_bounds = hover.window_bounds = all[part].offset(offset);
		hover.horizontal = true;
	}

	std::vector<recti> keyboard_parts() const override { return parts(bounds, _gap); }

	bool press_keyboard_part(const int index, ui::element_host& host) override
	{
		act(index, host);
		return true;
	}

	void dispatch_event(const view_element_event& event) override
	{
		if (event.type == view_element_event_type::invoke && event.host) act(_hover, *event.host);
		if (event.type == view_element_event_type::free_graphics_resources)
			for (const auto& t : _tiles) t.texture.reset();
	}

	view_controller_ptr controller_from_location(ui::element_host& host, const pointi loc, const pointi offset,
	                                             hit_test_context& ctx) override
	{
		const auto part = part_at(loc - offset, _gap);
		if (part < 0) return nullptr;
		const auto b = parts(bounds, _gap)[part].offset(offset);
		ctx.confine(b);
		return std::make_unique<clickable_controller>(host, *this, offset, b);
	}
};

constexpr int sidebar_visualization_size = 220;

// Vertical breathing room around each of the three lit visuals, so the gaps between them are equal
// by construction rather than by three separate guesses.
constexpr int visual_margin = 7;

// The keyboard passes over the pie: a click finds its media type on the disc as drawn, which no rectangle describes.
class sidebar_file_type_element final : public view_element, public no_keyboard_parts
{
public:
	bool _center_hover = false;
	mutable bool _pie_invalid = true;
	std::string _text;
	view_state& _state;

	struct pie_chart_entry
	{
		int id = 0;
		uint64_t count = 0;
		core::file_size size;
		file_group_ref group = file_group::other;
		bool focus = false;
	};

	static constexpr int chart_segment_count = ui::pie_chart_segment_count;
	std::array<pie_chart_entry, chart_segment_count> _file_type_entries;
	uint32_t _generation = 0;

	sidebar_file_type_element(view_state& state) noexcept :
		view_element(view_element_style::has_tooltip | view_element_style::can_invoke | flex_item::center),
		_state(state)
	{
	}

	void populate(const df::file_group_histogram& summary)
	{
		struct group_count
		{
			int64_t weight;
			uint64_t count;
			core::file_size size;
			file_group_ref group;
		};

		std::vector<group_count> counts;
		counts.reserve(file_group::max_count);

		for (auto i = 0; i < file_group::max_count; ++i)
		{
			const auto c = summary.counts[i];
			if (c.count == 0) continue;

			// Cube root: a collection is mostly photographs, and a pie drawn to a linear share
			// would leave every other media type too thin to read or to aim at.
			const auto weight = std::max<int64_t>(1, core::round(std::cbrt(static_cast<double>(c.count))));
			counts.emplace_back(weight, c.count, c.size, file_group_from_index(i));
		}

		// Largest first. Segment zero sits at the back of the tilted disc, where a wedge is seen
		// whole; the front is where the extruded rim eats into it.
		std::ranges::sort(counts, [](auto&& left, auto&& right) { return left.weight > right.weight; });

		for (auto&& e : _file_type_entries)
		{
			e = {};
		}

		const auto group_count_shown = std::min(static_cast<int>(counts.size()), chart_segment_count);

		if (group_count_shown > 0)
		{
			auto total_weight = 0ll;
			for (auto i = 0; i < group_count_shown; ++i) total_weight += counts[i].weight;

			// Largest remainder, so the shares always sum to the whole disc and no group present in
			// the collection is rounded out of the chart it is supposed to appear in.
			std::vector<int> shares(group_count_shown, 1);
			std::vector<double> remainders(group_count_shown, 0.0);
			auto assigned = group_count_shown;

			for (auto i = 0; i < group_count_shown && assigned < chart_segment_count; ++i)
			{
				const auto exact = static_cast<double>(chart_segment_count - group_count_shown) * counts[i].weight /
				                   total_weight;
				const auto whole = static_cast<int>(exact);
				shares[i] += whole;
				remainders[i] = exact - whole;
				assigned += whole;
			}

			while (assigned < chart_segment_count)
			{
				auto best = 0;
				for (auto i = 1; i < group_count_shown; ++i)
					if (remainders[i] > remainders[best]) best = i;
				shares[best] += 1;
				remainders[best] = -1.0;
				assigned += 1;
			}

			auto segment = 0;

			for (auto i = 0; i < group_count_shown; ++i)
			{
				for (auto k = 0; k < shares[i] && segment < chart_segment_count; ++k, ++segment)
				{
					auto&& e = _file_type_entries[segment];
					e.id = segment;
					e.group = counts[i].group;
					e.count = counts[i].count;
					e.size = counts[i].size;
				}
			}

			while (segment < chart_segment_count)
			{
				_file_type_entries[segment] = _file_type_entries[segment - 1];
				_file_type_entries[segment].id = segment;
				segment += 1;
			}
		}

		const auto total_items = summary.total_items();
		_text = format_total_text(total_items, true);
		_generation += 1;
		_pie_invalid = true;
	}

	file_group_ref focused_group() const
	{
		for (const auto& e : _file_type_entries)
		{
			if (e.focus) return e.group;
		}

		return nullptr;
	}

	// The whole media type lifts, not the sixty-fourth of the disc the pointer happens to be over.
	// Clicking searches the media type and the bubble describes the media type, so highlighting one
	// sliver of it named a target the user was not being offered.
	bool hover_file_type(const int segment)
	{
		const auto group = segment >= 0 && segment < chart_segment_count ? _file_type_entries[segment].group : nullptr;

		auto changed = false;

		for (auto&& e : _file_type_entries)
		{
			const auto focus = group != nullptr && e.group == group && e.count > 0;

			if (e.focus != focus)
			{
				changed = true;
				e.focus = focus;
			}
		}

		return changed;
	}

	void tooltip(view_hover_element& hover, const pointi /*loc*/, const pointi element_offset) const override
	{
		hover.active_delay = bubble_delay::immediate;
		if (_center_hover)
		{
			const auto file_types = _state.item_index.file_types();
			const auto index_roots = _state.item_index.includes_with_totals();
			const auto total = file_types.total_items();
			const auto num = platform::format_number(core::to_string(total.count));
			const auto num_folder = platform::format_number(
				core::to_string(_state.item_index.stats.index_folder_count));
			const auto size = platform::format_size(total.size);
			const auto text = str_format(tt.total_title.sv(), num, size, num_folder);

			hover.elements->add(std::make_unique<text_element>(tt.collection_title, render::font_face::title,
			                                                   render::text_style::multiline, flex_item::line_break));
			hover.elements->add(std::make_unique<text_element>(text, render::font_face::dialog,
			                                                   render::text_style::multiline, flex_item::line_break));

			hover.elements->add(std::make_unique<divider_element>());
			hover.elements->add(std::make_unique<summary_control>(file_types, flex_item::line_break));

			auto table = std::make_unique<ui::table_element>(flex_item::line_break);
			table->no_shrink_col[1] = true;
			table->no_shrink_col[2] = true;

			for (const auto& f : index_roots)
			{
				auto folder_text = std::make_unique<text_element>(f.folder.text());
				folder_text->foreground_color(core::emphasize(ui::style::colors.view_text));
				auto count_text = std::make_unique<text_element>(core::format_count(f.count),
				                                                 render::text_style::single_line_far);
				auto size_text = std::make_unique<text_element>(platform::format_size(f.size),
				                                                render::text_style::single_line_far);
				table->add(std::move(folder_text), std::move(count_text), std::move(size_text));
			}

			hover.elements->add(std::move(table));
			hover.elements->add(std::make_unique<divider_element>());
			hover.elements->add(std::make_unique<text_element>(tt.options_title));
			add_shortcut_hint(hover, _state.find_command(commands::options));

			hover.preferred_size = view_hover_element::default_preferred_size + 64;
		}
		else
		{
			// One bubble for the media type, not one per segment: a hovered type now owns every
			// segment it was allotted, and the bubble describes the type rather than the sliver.
			for (const auto& e : _file_type_entries)
			{
				if (e.focus)
				{
					const auto ft = e.group;
					const auto icon = ft->icon;
					const auto num = platform::format_number(core::to_string(e.count));
					const auto size = platform::format_size(e.size);

					hover.elements->add(make_icon_element(icon, flex_item::no_break));
					hover.elements->add(
						std::make_unique<text_element>(ft->display_name(e.count > 1), render::font_face::title,
					                                   render::text_style::multiline, flex_item::line_break));

					const auto text = str_format(tt.collection_contains.sv(), num, ft->display_name(e.count > 1), size);
					hover.elements->add(std::make_unique<text_element>(text, render::font_face::dialog,
					                                                   render::text_style::multiline,
					                                                   flex_item::line_break));
					break;
				}
			}

			if (!hover.elements->is_empty())
			{
				hover.preferred_size = core::mul_div(view_hover_element::default_preferred_size, 2, 3);
			}
		}

		hover.active_bounds = hover.window_bounds = bounds.offset(element_offset);
		hover.horizontal = true;
	}

	void hover(interaction_context& ic) override
	{
		const auto logical_bounds = bounds.offset(ic.element_offset);
		auto center_hover = false;
		auto segment = -1;

		// What was drawn answers what is under the pointer. A tilted, extruded disc has no angle
		// about its own centre that agrees with its silhouette, so recomputing one would offer the
		// user a wedge next to the one they can see themselves pointing at.
		if (logical_bounds.contains(ic.loc) && _chart.extent() == logical_bounds.extent())
		{
			const auto id = _chart.id_at({ic.loc.x - logical_bounds.left, ic.loc.y - logical_bounds.top});

			if (id == ui::pie_chart_hole_id) center_hover = true;
			else if (id >= ui::pie_chart_wedge_id_base) segment = id - ui::pie_chart_wedge_id_base;
		}

		auto changed = hover_file_type(segment);

		if (_center_hover != center_hover)
		{
			_center_hover = center_hover;
			changed = true;
		}

		if (changed)
		{
			ic.redraw = true;
			_state.invalidate_view(view_invalid::tooltip);
		}
	}

	void dispatch_event(const view_element_event& event) override
	{
		if (event.type == view_element_event_type::free_graphics_resources)
		{
			// The key cannot see a device change, so the texture is dropped and the pie re-rasterised.
			_tex.reset();
			_rendered = {};
			_pie_invalid = true;
			return;
		}

		if (event.type == view_element_event_type::invoke)
		{
			if (_center_hover)
			{
				_state.invoke(commands::options);
			}
			else
			{
				for (const auto& e : _file_type_entries)
				{
					if (e.focus)
					{
						_state.open(event.host, df::search_t().add_media_type(e.group), {});
						break;
					}
				}
			}
		}
	}

	mutable render::texture_ptr _tex;
	mutable ui::chart_surface _chart;

	// Every input the pixels depend on. A key that omits one serves the wedge the pointer left, or
	// one theme's well floor under another.
	struct render_key
	{
		sizei extent;
		core::color32 hole_color = 0;
		uint32_t generation = 0;
		file_group_ref raised = nullptr;
		bool center_hover = false;

		bool operator==(const render_key& other) const
		{
			return extent == other.extent && hole_color == other.hole_color && generation == other.generation &&
			       raised == other.raised && center_hover == other.center_hover;
		}
	};

	mutable render_key _rendered;

	void render(render::draw_context& dc, const pointi element_offset) const override
	{
		const auto logical_bounds = bounds.offset(element_offset);
		const auto extent = logical_bounds.extent();

		if (extent.cx < 8 || extent.cy < 8) return;

		if (!_tex)
		{
			_tex = dc.create_texture();
			if (!_tex) return;
		}

		// The well floor is opaque so the total reads against a surface of its own, and so the
		// centre has pixels the pointer can claim for Options, which opens on the collection.
		auto hole_color = core::darken(ui::style::colors.sidebar_background, 0.35f);

		if (_center_hover)
		{
			const auto tracking = is_style_bit_set(view_element_style::tracking);
			const auto selected = is_style_bit_set(view_element_style::selected);
			hole_color = view_handle_color(selected, true, tracking, dc.frame_has_focus, true).rgba();
		}

		if (_state.item_index.detecting > 0)
		{
			hole_color = ui::style::colors.important_background;
		}

		const render_key key{extent, hole_color, _generation, focused_group(), _center_hover};

		if (_pie_invalid || !(_rendered == key))
		{
			if (_chart.prepare(extent))
			{
				ui::pie_chart_scene scene;

				for (auto i = 0; i < chart_segment_count; ++i)
				{
					const auto& e = _file_type_entries[i];
					const auto color = e.count > 0 ? e.group->color
					                               : core::lighten(ui::style::colors.sidebar_background, 0.25f);

					scene.wedges[i] = {
						core::abgr(e.focus ? core::lighten(color, 0.14f) : color),
						static_cast<uint16_t>(ui::pie_chart_wedge_id_base + i),
						e.focus,
					};
				}

				scene.hole_color = core::abgr(hole_color);
				scene.hole_id = ui::pie_chart_hole_id;

				ui::render_pie_chart(_chart, scene);
				_tex->update(_chart.pixels());
				_rendered = key;
				_pie_invalid = false;
			}
		}

		const auto clr = core::color(dc.colors.foreground, dc.colors.alpha);

		if (_chart.is_ready())
		{
			dc.draw_texture(_tex, recti(logical_bounds.top_left(), _chart.extent()), dc.colors.alpha);
		}

		dc.draw_text(_text, logical_bounds, render::font_face::dialog, render::text_style::multiline_center, clr, {});
	}

	sizei measure(render::measure_context& mc, const int width_limit) const override
	{
		// Wider than it is tall, because the disc is tilted. The two spare pixels are the margin the
		// rasteriser keeps around the silhouette.
		const auto size = std::min(width_limit, core::round(sidebar_visualization_size * mc.scale_factor));
		return {size, core::round(size * ui::pie_chart_aspect) + 2};
	}

	view_controller_ptr controller_from_location(ui::element_host& host, const pointi loc, const pointi element_offset,
	                                             hit_test_context& ctx) override
	{
		return default_controller_from_location(*this, host, loc, element_offset, ctx);
	}

	void layout(render::measure_context& /*mc*/, const recti bounds_in) override
	{
		if (bounds != bounds_in)
		{
			_pie_invalid = true;
			bounds = bounds_in;
		}
	}
};

// Year columns pan through the collection; each month's drawn silhouette is its click and hover target.
struct sidebar_history_element final : view_element, keyboard_parts_source
{
	static constexpr int col_count = 12;
	static constexpr int row_count = 12;
	static constexpr int invalid_hover = -1;
	static constexpr int base_row_height = 8;

	// The block's depth vector and the clear space between months, in unscaled pixels, plus how far a
	// hovered block floats. Depth is an upper bound: measure() shrinks it to what the cell can spare.
	static constexpr int base_depth_x = 2;
	static constexpr int base_gap = 2;
	static constexpr int base_lift = 2;

	// Which way the scene recedes: +1 is away up and to the right, -1 away up and to the left. The
	// row skew and the block's own depth are both driven from here, because a grid receding one way
	// under blocks receding the other is not a projection of anything.
	static constexpr int base_recede_x = 1;

	static constexpr int base_skew_pad = 2;

	static constexpr int base_year_width = 16;

	static constexpr uint16_t month_id_base = 1;

	view_state& _state;
	std::array<df::date_counts, col_count * df::max_history_years> _counts{};
	std::array<core::file_path, col_count * df::max_history_years> _representative_paths{};
	mutable sidebar_tooltip_thumbnail _tooltip_thumbnail;

	// The years offered, as populate() worked them out, and whether the user typed where they start.
	df::history_range _offered;
	bool _start_is_typed = false;

	// The years drawn: those offered, reaching back as far as the element is wide enough to show, so it
	// ends at this year however wide the sidebar is. A start worked out from the collection was only a
	// guess at where its history begins, so the years before it are offered too; a typed one is not.
	df::history_range _range;
	double _pan_years = 0;
	double _pan_origin = 0;
	bool _pan_origin_user_set = false;
	bool _window_is_user_set = false;

	int _hover_month = invalid_hover;
	int _current_year = 0;
	int _current_month = 0;
	uint32_t _generation = 0;

	// The month the address box is showing, or zero. Marked in the calendar so the panel and the
	// listing agree about where in time the user is.
	int _shown_year = 0;
	int _shown_month = 0;

	mutable int row_height = base_row_height;
	mutable int _top_pad = 0;
	mutable int _skew_pad = base_skew_pad;
	mutable int _year_width = base_year_width;
	mutable int _label_height = 0;
	mutable int _row_travel = 0;
	mutable ui::calendar_chart_style _month_style{};

	double visible_years(const int width) const
	{
		const auto viewport = std::max(1, width - 2 * _skew_pad);
		return static_cast<double>(std::max(1, viewport - _row_travel)) / std::max(1, _year_width);
	}

	double max_pan_years(const int width) const { return std::max(0.0, _range.year_count() - visible_years(width)); }

	bool offers(const int year) const
	{
		return year >= (_start_is_typed ? _offered.first_year : _range.first_year) && year <= _range.last_year;
	}

	// Pan is counted from the first year drawn, so the year at the left edge is carried across a change
	// to it. A window the user has not moved stays on the most recent years.
	void fit_range(const int width)
	{
		const auto left_year = _range.first_year + _pan_years;
		const auto fill = static_cast<int>(std::ceil(visible_years(width)));
		const auto earliest = _current_year - df::max_history_years + 1;

		_range = {std::min(_offered.first_year, std::max(earliest, _offered.last_year - fill + 1)), _offered.last_year};

		_pan_years = _window_is_user_set ? std::clamp(left_year - _range.first_year, 0.0, max_pan_years(width))
		                                 : max_pan_years(width);
	}

	bool pan_to(const double years)
	{
		const auto value = std::clamp(years, 0.0, max_pan_years(bounds.width()));
		_window_is_user_set = true;
		if (_pan_years == value) return false;
		_pan_years = value;
		_hover_month = invalid_hover;
		_chart_invalid = true;
		_state.invalidate_view(view_invalid::view_redraw | view_invalid::tooltip);
		return true;
	}

	void begin_pan()
	{
		_pan_origin = _pan_years;
		_pan_origin_user_set = _window_is_user_set;
	}

	void cancel_pan()
	{
		pan_to(_pan_origin);
		_window_is_user_set = _pan_origin_user_set;
	}

	mutable render::texture_ptr _tex;
	mutable ui::chart_surface _chart;
	mutable bool _chart_invalid = true;

	struct render_key
	{
		sizei extent;
		core::color32 background = 0;
		core::color32 foreground = 0;
		uint32_t generation = 0;
		int hover_month = invalid_hover;
		int shown_year = 0;
		int shown_month = 0;
		int pan_pixels = 0;
		int row_height = 0;
		int depth = 0;

		bool operator==(const render_key& other) const
		{
			return extent == other.extent && background == other.background && foreground == other.foreground &&
			       generation == other.generation && hover_month == other.hover_month &&
			       shown_year == other.shown_year && shown_month == other.shown_month &&
			       pan_pixels == other.pan_pixels && row_height == other.row_height && depth == other.depth;
		}
	};

	mutable render_key _rendered;

	sidebar_history_element(view_state& state) noexcept :
		view_element(view_element_style::has_tooltip | view_element_style::can_invoke | flex_item::center),
		_state(state)
	{
		populate({}); // Set some defaults
	}

	// What the address box is showing, so the calendar can mark it. A search naming a month the
	// window does not cover moves the window: a mark nobody can see is not a mark.
	bool set_current_search(const df::search_t& search)
	{
		const auto parts = search.find_date_parts();
		const auto named = parts.year != 0 && parts.month != 0;
		const auto year = named ? parts.year : 0;
		const auto month = named ? parts.month : 0;
		auto changed = false;

		if (_shown_year != year || _shown_month != month)
		{
			_shown_year = year;
			_shown_month = month;
			changed = true;
		}

		if (changed && named) changed |= show_year(year);

		if (changed) _chart_invalid = true;
		return changed;
	}

	// Pans the calendar so a year it offers is in its window: a mark nobody can see is not a mark, and a month
	// nobody can see cannot be clicked. False when it was there already, or is not offered.
	bool show_year(const int year)
	{
		if (!offers(year) || bounds.width() <= 0) return false;

		const auto front = month_bounds(bounds, year, 0);
		const auto back = month_bounds(bounds, year, 11);
		const auto left = bounds.left + _skew_pad;
		if (front.left < left) return pan_to(year - _range.first_year);
		if (back.right > bounds.right - _skew_pad)
			return pan_to(_pan_years + static_cast<double>(back.right - bounds.right + _skew_pad) / _year_width);
		return false;
	}

	int offset_of_year(const int year) const { return _current_year - year; }

	void populate(const df::date_histogram& summary)
	{
		const auto now = core::utc_now().date();
		_current_year = now.year;
		_current_month = now.month;
		_counts = summary.dates;
		_representative_paths = summary.representative_paths;

		// A start year the user typed is an instruction, not a guess to be second-guessed. Only when
		// they have not said does the range get worked out from what was indexed.
		const auto start_year = setting.sidebar.history_start_year;

		_start_is_typed = start_year > 0;
		_offered = _start_is_typed ? df::history_range_from_start_year(start_year, _current_year)
		                           : df::history_auto_range(summary, _current_year);

		fit_range(bounds.width());
		_hover_month = invalid_hover;

		_generation += 1;
		_chart_invalid = true;
	}

	bool is_future(const int year, const int month) const
	{
		return year > _current_year || (year == _current_year && month >= _current_month);
	}

	void build_month_cells(std::vector<ui::calendar_chart_cell>& cells, const recti local, const sizei extent,
	                       const core::color32 foreground) const
	{
		uint64_t window_max = 0;

		for (auto year = _range.first_year; year <= _range.last_year; ++year)
		{
			if (!offers(year) || month_bounds(local, year, 11).right < local.left ||
			    month_bounds(local, year, 0).left >= local.right)
				continue;
			const auto offset = offset_of_year(year);
			if (offset < 0 || offset >= df::max_history_years) continue;
			for (auto m = 0; m < col_count; ++m)
			{
				window_max = std::max(window_max, static_cast<uint64_t>(_counts[offset * col_count + m].created));
			}
		}

		// A block may clear its own row and lean over the one above, which is what stops a busy
		// month reading like every other busy month. What it may not do is bury the month above:
		// each column remembers where the previous row's block topped out, and the next one is cut
		// short of it. Every month keeps a band of its own to be pointed at.
		std::array<int, df::max_history_years> previous_top{};
		std::ranges::fill(previous_top, std::numeric_limits<int>::min());

		const auto ceiling = std::max(1, 2 * row_height - _month_style.depth_y - 2);
		const auto min_exposed = std::max(3, _month_style.depth_y + 2);

		// December is at the back; January is drawn last, at the front.
		for (auto m = col_count - 1; m >= 0; --m)
		{
			for (auto year = _range.first_year; year <= _range.last_year; ++year)
			{
				const auto offset = offset_of_year(year);
				const auto column = year - _range.first_year;
				const auto cell = month_bounds(local, year, m);
				if (cell.bottom > extent.cy || cell.right < 0 || cell.left >= extent.cx) continue;

				const auto known = offset >= 0 && offset < df::max_history_years;
				const auto index = known ? offset * col_count + m : 0;

				// Months the collection has not reached yet are sockets with nothing in them, and
				// nothing to aim at: the edge of the collection's time is a fact worth showing
				// rather than a row of blocks that happen to be flat. So are the years before a start
				// the user typed, which fill the width without being offered.
				const auto future = !known || !offers(year) || is_future(year, m);
				const auto count = future ? 0u : static_cast<uint64_t>(_counts[index].created);
				const auto share = ui::chart_log_height(count, window_max);
				const auto hovered = !future && _hover_month == index;
				const auto shown = !future && year == _shown_year && m + 1 == _shown_month;

				const auto floor_y = cell.bottom - 1;
				auto height = share <= 0.0 ? 0 : std::max(1, core::round(share * ceiling));

				if (previous_top[column] == std::numeric_limits<int>::min())
				{
					// The first row leans into the pad measure() reserved for it, and no further
					// than the top of the element.
					height = std::min(height, floor_y - _month_style.depth_y);
				}
				else
				{
					height = std::min(height, floor_y - _month_style.depth_y - previous_top[column] - min_exposed);
				}

				height = std::clamp(height, 0, ceiling);
				previous_top[column] = floor_y - height - _month_style.depth_y;

				auto color = ui::style::colors.important_background;

				if (!hovered)
				{
					// Height carries the count and the tint repeats it, but only as far as a mid
					// tone: the globe beside it is a photograph of the world, and a grid of
					// near-white blocks took the panel over. The month being listed is the
					// exception - it is warm, so the panel and the listing agree at a glance.
					const auto tint = future ? 16 : count > 0 ? 55 + core::round(share * 90.0) : 32;
					color = shown ? core::lerp(ui::style::colors.sidebar_background,
					                           ui::style::colors.important_background, 200)
					              : core::lerp(ui::style::colors.sidebar_background, foreground, tint);
				}

				cells.emplace_back(cell, height, core::abgr(color),
				                   future ? ui::chart_surface::no_id : static_cast<uint16_t>(month_id_base + index),
				                   hovered || shown);
			}
		}
	}

	void render(render::draw_context& dc, const pointi element_offset) const override
	{
		const auto logical_bounds = bounds.offset(element_offset);
		const auto extent = logical_bounds.extent();

		if (extent.cx < 8 || extent.cy < 4) return;

		if (!_tex)
		{
			_tex = dc.create_texture();
			if (!_tex) return;
		}

		const render_key key{extent,
		                     ui::style::colors.sidebar_background,
		                     dc.colors.foreground,
		                     _generation,
		                     _hover_month,
		                     _shown_year,
		                     _shown_month,
		                     core::round(_pan_years * _year_width),
		                     row_height,
		                     _month_style.depth_x};

		if (_chart_invalid || !(_rendered == key))
		{
			if (_chart.prepare(extent))
			{
				const recti local(0, 0, extent.cx, extent.cy);
				std::vector<ui::calendar_chart_cell> months;
				months.reserve(_range.year_count() * col_count);

				build_month_cells(months, local, extent, dc.colors.foreground);

				ui::render_calendar_chart(_chart, months, _month_style);

				_tex->update(_chart.pixels());
				_rendered = key;
				_chart_invalid = false;
			}
		}

		if (_chart.is_ready())
		{
			const render::scoped_clip clip(dc, logical_bounds);
			dc.draw_texture(_tex, recti(logical_bounds.top_left(), _chart.extent()), dc.colors.alpha);
		}

		const auto color = core::color(dc.colors.foreground, dc.colors.alpha * 0.65f);
		if (_label_height == 0) return;
		const render::scoped_clip header_clip(dc, recti(logical_bounds.left, logical_bounds.top, logical_bounds.right,
		                                                logical_bounds.top + _label_height));
		for (auto year = _range.first_year; year <= _range.last_year; ++year)
		{
			const auto label = year_label_bounds(logical_bounds, year);
			if (label.is_empty() || !label.intersects(logical_bounds)) continue;
			dc.draw_text(core::to_string(year), label, render::font_face::dialog,
			             render::text_style::single_line_center, color, {});
		}
	}

	sizei measure(render::measure_context& mc, const int width_limit) const override
	{
		// Unlike the pie and the globe it is not a picture with a size of its own. It is as wide as the
		// sidebar, and a wider sidebar shows more years rather than wider ones.
		const auto width = width_limit;

		row_height = std::max(1, core::round(mc.scale_factor * base_row_height));
		_skew_pad = core::round(mc.scale_factor * base_skew_pad);
		_year_width = std::max(1, core::round(mc.scale_factor * base_year_width));
		const auto label = mc.measure_text(core::to_string(_current_year), render::font_face::dialog,
		                                   render::text_style::single_line, 10000);
		_label_height = label.cx <= _year_width * 4 ? label.cy : 0;
		_row_travel = core::round(mc.scale_factor * 12);
		const auto depth = base_recede_x * std::clamp(_year_width / 4, 1, core::round(mc.scale_factor * base_depth_x));

		_month_style = {
			depth,
			// Tipped up steeper than the depth is wide. Seen nearly side on a block reads as a
			// rectangle with a smear along one edge; it is the visible cap that makes it a solid.
			std::max(2, core::round(std::abs(depth) * 1.3)),
			std::max(1, core::round(mc.scale_factor * base_gap)),
			std::max(1, core::round(mc.scale_factor * base_lift)),
		};

		// The room a first-row block needs to lean into. Without it the newest year - usually the
		// busiest - would be the one year that could not reach the full height, and the scale it
		// set for every row below it would be a scale it could not itself be drawn at.
		_top_pad = _label_height + std::max(0, row_height - 1);

		return {width, _top_pad + row_count * row_height + 1};
	}

	void layout(render::measure_context& mc, const recti bounds_in) override
	{
		view_element::layout(mc, bounds_in);
		fit_range(bounds.width());
		_chart_invalid = true;
	}

	recti month_bounds(const recti logical_bounds, const int year, const int month) const
	{
		const auto left = logical_bounds.left + _skew_pad + (year - _range.first_year) * _year_width +
		                  core::mul_div(month, _row_travel, 11) - core::round(_pan_years * _year_width);
		const auto top = logical_bounds.top + _top_pad + (11 - month) * row_height;
		return {left, top, left + _year_width, top + row_height};
	}

	recti year_label_bounds(const recti logical_bounds, const int year) const
	{
		if (_label_height == 0 || year % 5 != 0) return {};
		const auto x = month_bounds(logical_bounds, year, 11).center().x;
		return {x - _year_width * 2, logical_bounds.top, x + _year_width * 2, logical_bounds.top + _label_height};
	}

	view_controller_ptr controller_from_location(ui::element_host& host, const pointi loc, const pointi element_offset,
	                                             hit_test_context& ctx) override;

	bool wheel(const pointi loc, const pointi element_offset, const int delta) override
	{
		if (!bounds.offset(element_offset).contains(loc)) return false;
		pan_to(_pan_years - delta / 120.0);
		return true;
	}

	bool hover_month_is_valid() const { return _hover_month != invalid_hover; }

	void tooltip(view_hover_element& hover, const pointi /*loc*/, const pointi element_offset) const override
	{
		if (hover_month_is_valid())
		{
			hover.active_delay = bubble_delay::immediate;
			const auto m = _hover_month % col_count;
			const auto date_index = _hover_month;
			const auto date_count = _counts[date_index];
			const auto month = core::month(m + 1, true);
			const auto year_number = _current_year - _hover_month / col_count;
			const auto year = core::to_string(year_number);
			auto anchor = month_bounds(bounds, year_number, m);
			anchor.left += std::max(0, -_month_style.depth_x);
			anchor.right -= std::max(1, _month_style.gap) + std::max(0, _month_style.depth_x);
			hover.window_bounds = anchor.offset(element_offset);

			hover.elements->add(make_icon_element(icon_index::time, flex_item::no_break));
			hover.elements->add(std::make_unique<text_element>(month, render::font_face::title,
			                                                   render::text_style::multiline, flex_item::no_break));
			hover.elements->add(std::make_unique<text_element>(year, render::font_face::title,
			                                                   render::text_style::multiline, flex_item::line_break));
			_tooltip_thumbnail.add(hover, _state, _representative_paths[date_index]);
			hover.elements->add(std::make_unique<text_element>(tt.collection_contains2, render::font_face::dialog,
			                                                   render::text_style::multiline, flex_item::new_line));

			auto table = std::make_unique<ui::table_element>(flex_item::center);
			auto num1 = std::make_unique<text_element>(platform::format_number(core::to_string(date_count.created)),
			                                           render::text_style::single_line_far);
			auto num2 = std::make_unique<text_element>(platform::format_number(core::to_string(date_count.modified)),
			                                           render::text_style::single_line_far);
			table->add(std::move(num1),
			           std::make_unique<text_element>(str_format(tt.items_created_fmt.sv(), month, year)));
			table->add(std::move(num2),
			           std::make_unique<text_element>(str_format(tt.items_modified_fmt.sv(), month, year)));
			hover.elements->add(std::move(table));

			hover.elements->add(std::make_unique<action_element>(tt.open_created_modified));
		}

		hover.active_bounds = bounds.offset(element_offset);
		hover.horizontal = true;
	}

	void hover(interaction_context& ic) override
	{
		const auto logical_bounds = bounds.offset(ic.element_offset);
		auto month = invalid_hover;

		// A block that has risen no longer fills the cell it was laid out in, so the drawn
		// silhouette is what decides. Months the collection has not reached record no identity and
		// so cannot be aimed at.
		if (logical_bounds.contains(ic.loc) && !_chart_invalid && _chart.extent() == logical_bounds.extent())
		{
			const auto id = _chart.id_at({ic.loc.x - logical_bounds.left, ic.loc.y - logical_bounds.top});

			if (id >= month_id_base && id < month_id_base + _counts.size()) month = id - month_id_base;
		}

		if (month != _hover_month)
		{
			_hover_month = month;
			ic.redraw = true;
			_state.invalidate_view(view_invalid::tooltip);
		}
	}

	void dispatch_event(const view_element_event& event) override
	{
		if (event.type == view_element_event_type::free_graphics_resources)
		{
			// The key cannot see a device change, so the texture is dropped and the calendar re-rasterised.
			_tex.reset();
			_rendered = {};
			_chart_invalid = true;
			return;
		}

		if (event.type != view_element_event_type::invoke) return;

		if (hover_month_is_valid() && event.host)
		{
			open_month(*event.host, _current_year - _hover_month / col_count, _hover_month % col_count);
		}
	}

	// The months the keyboard reaches - those the collection has reached, in the years the window shows - earliest
	// first, so Left and Right step through time. month is from 0.
	std::vector<std::pair<int, int>> keyboard_months() const
	{
		std::vector<std::pair<int, int>> months;

		for (auto year = _range.first_year; year <= _range.last_year; ++year)
		{
			const auto offset = offset_of_year(year);
			if (!offers(year) || offset < 0 || offset >= df::max_history_years) continue;

			for (auto m = 0; m < col_count; ++m)
			{
				const auto cell = month_bounds(bounds, year, m);
				if (!is_future(year, m) && cell.left >= bounds.left && cell.right <= bounds.right)
					months.emplace_back(year, m);
			}
		}

		return months;
	}

	std::vector<recti> keyboard_parts() const override
	{
		std::vector<recti> parts;
		for (const auto& [year, m] : keyboard_months()) parts.emplace_back(month_bounds(bounds, year, m));
		return parts;
	}

	// A click finds its month among the blocks as they are drawn, which no rectangle describes, so a month the
	// keyboard presses is opened here.
	bool press_keyboard_part(const int index, ui::element_host& host) override
	{
		const auto months = keyboard_months();
		if (index >= 0 && index < static_cast<int>(months.size()))
			open_month(host, months[index].first, months[index].second);
		return true;
	}

	void open_month(ui::element_host& host, const int year, const int month) const
	{
		// The calendar buckets on the same capture-first ladder the tile shows, so the click has to
		// ask for that key rather than the Created concept.
		const auto ks = platform::current_key_state();
		const auto type = ks.control ? df::date_parts_prop::modified : df::date_parts_prop::original;
		_state.open(&host, df::search_t().day(0, month + 1, year, type), {});
	}
};

class history_pan_controller final : public view_controller
{
	sidebar_history_element& _element;
	pointi _element_offset;
	bool _tracking = false;
	bool _dragged = false;

	void invalidate() const { _host.frame().invalidate(); }

	void update_hover(const pointi loc)
	{
		interaction_context ic{loc, _element_offset, false};
		_element.hover(ic);
		if (ic.redraw) invalidate();
	}

public:
	history_pan_controller(ui::element_host& host, sidebar_history_element& element, const pointi offset,
	                       const recti bounds) :
		view_controller(host, bounds), _element(element), _element_offset(offset)
	{
	}

private:
	void released() noexcept override
	{
		if (_tracking) _element.cancel_pan();
		update_hover({-1, -1});
	}

public:
	platform::cursor cursor() const override
	{
		return _tracking ? platform::cursor::hand_up : platform::cursor::hand_down;
	}

	// Where the pointer was last seen over the calendar.
	pointi last_loc() const { return _last_loc; }

	bool on_event(const ui::controller_event& event) override
	{
		return ui::dispatch(event,
		                    [this](const ui::pointer_down_event& e)
		{
			if (e.button != platform::pointer_button::left) return;
			_tracking = true;
			_dragged = false;
			_element.begin_pan();
			_host.invalidate(ui::host_invalid::tooltip);
		},
		                    [this](const ui::pointer_move_event& e)
		{
			_last_loc = e.loc;
			if (!_tracking)
			{
				update_hover(e.loc);
				return;
			}
			const auto delta = e.loc.x - _start_loc.x;
			_dragged |= std::abs(delta) > 3;
			if (_dragged && _element.pan_to(_element._pan_origin - static_cast<double>(delta) / _element._year_width))
				invalidate();
		},
		                    [this](const ui::pointer_up_event& e)
		{
			if (e.button != platform::pointer_button::left) return;
			if (!_tracking) return;
			_tracking = false;
			update_hover(e.loc);
			_host.invalidate(ui::host_invalid::tooltip);
			if (!_dragged && _bounds.contains(e.loc))
				_element.dispatch_event({view_element_event_type::invoke, &_host});
		}, [this](const ui::escape_event&) -> bool
		{
			if (!_tracking) return false;
			_tracking = false;
			_dragged = true;
			_element.cancel_pan();
			invalidate();
			return true;
		});
	}

	void popup_from_location(view_hover_element& hover) override
	{
		if (!_tracking) _element.tooltip(hover, _last_loc, _element_offset);
	}
};

inline view_controller_ptr sidebar_history_element::controller_from_location(ui::element_host& host, const pointi loc,
                                                                             const pointi element_offset,
                                                                             hit_test_context& /*ctx*/)
{
	if (!bounds.offset(element_offset).contains(loc)) return nullptr;
	return std::make_unique<history_pan_controller>(host, *this, element_offset, bounds.offset(element_offset));
}

// The keyboard passes over the globe itself - a click finds its place on the turning globe as drawn, which no
// rectangle describes - and reaches the button in its corner, which expands it into Explore.
class sidebar_map_element final : public view_element, public keyboard_parts_source
{
	view_state& _state;

	core::const_surface_ptr _surface;
	core::const_surface_ptr _surface_original;
	globe_renderer _renderer;
	mutable render::texture_ptr _tex;
	mutable core::surface_ptr _globe_surface;
	mutable render::texture_ptr _marker_tex;
	mutable int _marker_size = 0;
	mutable core::color32 _marker_color = 0;

	mutable bool _tex_invalid = true;
	mutable sizei _rendered_extent;
	df::location_heat_map _summary;

	// The coordinate facing the viewer. It starts on the collection and stays wherever the user
	// last dragged it; a drag is theirs to keep, so a later publish never yanks it back. Explore's globe is
	// the same globe larger: each faces where the user last turned either, and this counts the turns seen.
	gps_coordinate _view;
	gps_coordinate _drag_start_view;
	bool _view_is_user_set = false;
	bool _drag_start_view_is_user_set = false;
	uint32_t _globe_turns_seen = 0;

	std::vector<map_location_area> _locations;
	core::hash_map<uint32_t, map_location_area> _resolved_areas;

	struct representative_item
	{
		core::file_path path;
		df::item_element_ptr item;
	};

	mutable core::hash_map<uint32_t, representative_item> _representatives;
	mutable df::unique_paths _thumbnail_requests;
	int _hover_location = -1;
	bool _expand_hovered = false;

	// Issue #119: the display language bit that _resolved_areas / _locations names were resolved
	// under. When the UI language changes the cached place names must be dropped and re-resolved,
	// otherwise the map keeps showing the previous language's names until the collection changes.
	int _resolved_lang_bit = -1;

	// Naming an area reads the gazetteer, so it runs on the location worker. These track the
	// requests in flight and make any answer that arrives after a language change discardable.
	core::hash_set<uint32_t> _resolving_areas;
	uint32_t _resolved_generation = 0;

	// The sphere fills the element, which is square and the same size as the pie chart above it.
	globe_projection projection(const pointi element_offset) const
	{
		const auto logical_bounds = bounds.offset(element_offset);
		const auto radius = std::min(logical_bounds.width(), logical_bounds.height()) / 2 - 1;
		return {_view, logical_bounds.center(), static_cast<double>(std::max(radius, 1))};
	}

public:
	// The button in the element's corner that expands the globe into Explore's, in the corner the sphere leaves
	// clear, so it covers none of the world.
	recti expand_bounds(const pointi element_offset) const
	{
		const auto logical_bounds = bounds.offset(element_offset);
		const auto radius = std::min(logical_bounds.width(), logical_bounds.height()) / 2;
		const auto size = std::clamp(radius / 4, 12, 48);
		const auto pad = std::max(1, size / 8);
		return {logical_bounds.right - size - pad, logical_bounds.bottom - size - pad, logical_bounds.right - pad,
		        logical_bounds.bottom - pad};
	}

	std::vector<recti> keyboard_parts() const override { return {expand_bounds({})}; }

	bool set_expand_hovered(const bool hovered) { return std::exchange(_expand_hovered, hovered) != hovered; }

	// The button in the corner pressed: Explore opens.
	void expand() const { _state.invoke(commands::explore); }

	bool press_keyboard_part(const int /*index*/, ui::element_host& /*host*/) override
	{
		expand();
		return true;
	}

private:
	// Where an area is drawn, or nothing when it is on the far side. The user turns the globe to
	// reach those; nothing off the near hemisphere is drawn or aimed at.
	std::optional<pointi> location_to_view(const map_location_area& location, const pointi element_offset) const
	{
		return projection(element_offset).project(location.position);
	}

	// How close the pointer has to be to claim a marker. design.md targeting: the pointer has to be
	// ON one, so the globally nearest area is never picked out of empty ocean.
	int grab_radius() const { return std::max(bounds.height() / 8, 4); }

	// The hovered area is marked with a translucent disc rather than a filled box: a square drawn
	// on a sphere reads as a sticker stuck to it, and an opaque one hides the place it names.
	// Built as a surface so the hardware and software backends draw the same marker.
	void update_marker(render::draw_context& dc, const int diameter) const
	{
		const auto clr = core::bgr(ui::style::colors.important_background);

		// Keyed on the colour as well as the size: the accent colour is a theme value, and a key
		// that omits an input serves one theme's marker under another.
		if (_marker_tex && _marker_size == diameter && _marker_color == clr) return;

		if (!_marker_tex)
		{
			_marker_tex = dc.create_texture();
			if (!_marker_tex) return;
		}

		const auto surface = std::make_shared<core::surface>();

		// A failed alloc still reports the requested extent, so the marker has to be abandoned before
		// the loop below writes through the null it handed back. Leaving the key unset retries.
		if (!surface->alloc(diameter, diameter, core::pixel_format::bgra8)) return;

		const auto centre = (diameter - 1) / 2.0;
		const auto radius = diameter / 2.0;

		for (auto y = 0; y < diameter; ++y)
		{
			auto* const line = std::bit_cast<core::color32*>(surface->pixels_line(y));

			for (auto x = 0; x < diameter; ++x)
			{
				const auto dx = x - centre;
				const auto dy = y - centre;
				const auto distance = std::sqrt(dx * dx + dy * dy);
				const auto edge = std::clamp(radius - distance + 0.5, 0.0, 1.0);

				// A quiet wash inside and a brighter rim, so the marker rings the place rather
				// than covering it.
				const auto ring = (distance / radius - 0.82) / 0.13;
				const auto alpha = std::clamp((0.20 + 0.68 * std::exp(-0.5 * ring * ring)) * edge, 0.0, 1.0);
				const auto scale = static_cast<uint32_t>(alpha * 256.0);

				const auto rb = ((clr & 0x00FF00FFu) * scale >> 8) & 0x00FF00FFu;
				const auto g = ((clr & 0x0000FF00u) * scale >> 8) & 0x0000FF00u;
				line[x] = (static_cast<uint32_t>(core::round(alpha * 255.0)) << 24) | rb | g;
			}
		}

		_marker_tex->update(surface);
		_marker_size = diameter;
		_marker_color = clr;
	}

	static std::string display_name(const map_location_area& location) { return location.name; }

	static uint32_t area_key(const map_location_area& area)
	{
		return static_cast<uint32_t>(area.cell.x) | (static_cast<uint32_t>(area.cell.y) << 8) |
		       (static_cast<uint32_t>(std::countr_zero(static_cast<unsigned>(area.cell_span))) << 16);
	}

	static uint32_t area_key(const pointi cell, const int cell_span)
	{
		return static_cast<uint32_t>(cell.x) | (static_cast<uint32_t>(cell.y) << 8) |
		       (static_cast<uint32_t>(std::countr_zero(static_cast<unsigned>(cell_span))) << 16);
	}

	// Issue #119: drop cached place names when the UI display language changes so the map
	// re-resolves them in the new language instead of showing the previous one.
	void invalidate_stale_language()
	{
		const auto lang_bit = _state.item_index.locations().display_language_bit();
		if (lang_bit == _resolved_lang_bit) return;
		_resolved_lang_bit = lang_bit;
		_resolved_areas.clear();
		_resolving_areas.clear();
		++_resolved_generation;
		for (auto& location : _locations) location.name.clear();
	}

	// The gazetteer lookups this needs read a file, so they never run here. The answer is memoized;
	// a miss queues the work and the published result invalidates the tooltip that asked.
	void resolve_area(map_location_area& area)
	{
		core::assert_true(platform::is_ui_thread());
		invalidate_stale_language();

		if (!area.name.empty()) return;

		const auto key = area_key(area);
		if (const auto found = _resolved_areas.find(key);
		    found != _resolved_areas.end() && found->second.has_same_photo_bounds(area))
		{
			const auto count = area.count;
			area = found->second;
			area.count = count;
			return;
		}

		if (!_resolving_areas.emplace(key).second) return;

		// The answer lands only while the element lives.
		auto resolved_here = _scope.guard(
			[this, key, generation = _resolved_generation](const map_location_area& resolved)
		{
			// A language change cleared the memo, which makes anything still in flight an answer to a question
			// nobody is asking now.
			if (generation != _resolved_generation) return;

			_resolving_areas.erase(key);
			_resolved_areas[key] = resolved;

			for (auto& location : _locations)
			{
				if (area_key(location) == key && location.has_same_photo_bounds(resolved))
				{
					const auto count = location.count;
					location = resolved;
					location.count = count;
				}
			}

			_state.map_locations(_locations);
			_state.invalidate_view(view_invalid::tooltip);
		});

		_state.queue_location(
			[&state = _state, resolved_here = std::move(resolved_here), request = area](const location_cache& locations)
		{
			// A place may only name the area from within its attribution radius, so a distant city is never
			// borrowed as the answer for an empty region.
			const auto selected = name_map_area(locations, request);

			auto resolved = request;
			resolved.name = selected.id == 0 ? std::string(tt.location_remote.sv()) : qualified_name(selected);
			resolved.state = selected.state;
			resolved.country = selected.country;
			resolved.population = selected.population;
			resolved.place_position = selected.id == 0 ? gps_coordinate{} : selected.position;

			state.queue_ui([resolved_here, resolved = std::move(resolved)]() mutable { resolved_here(resolved); });
		});
	}

public:
	sidebar_map_element(view_state& state, const core::const_surface_ptr& s) :
		view_element(view_element_style::has_tooltip | view_element_style::can_invoke | flex_item::center),
		_state(state), _surface_original(globe_composite_water(s))
	{
		_surface = _surface_original;
		_renderer.set_source(_surface);
	}

	int cell_span() const
	{
		// Half the world faces the viewer at any moment, whatever the view is, so the areas the
		// globe folds cells into no longer depend on a crop.
		return map_location_cell_span(df::location_heat_map::map_width / 2, bounds.width());
	}

	// Where the collection deserves to be seen from: the count-weighted mean of its places. An
	// Australian collection opens on Australia and a US one on the US, without either being named.
	void frame_on_collection()
	{
		if (_view_is_user_set) return;

		globe_framer framer;
		for (const auto& location : _locations) framer.add(location.position, location.count);

		const auto framed = framer.view();
		if (!framed.is_valid() || framed == _view) return;

		_view = framed;
		_tex_invalid = true;
	}

	// The drag owns the view from the moment it turns, so an index publish mid-gesture cannot
	// reframe the globe under the pointer. A click that never moved is not a drag and leaves the
	// framing free to follow the collection.
	void begin_drag()
	{
		_drag_start_view = _view;
		_drag_start_view_is_user_set = _view_is_user_set;
	}

	// Escape unwinds the turn, so it has to unwind the pin the turn set as well. A cancelled drag is
	// not a choice of view, and a latched flag would stop the globe following the collection for the
	// rest of the session.
	void cancel_drag(const pointi element_offset)
	{
		drag_to({0, 0}, element_offset);
		_view_is_user_set = _drag_start_view_is_user_set;
	}

	bool drag_to(const pointi drag, const pointi element_offset)
	{
		const auto turned = globe_view_from_drag(_drag_start_view, drag, projection(element_offset).radius());
		if (turned == _view) return false;

		_view = turned;
		_view_is_user_set = true;
		_tex_invalid = true;
		_hover_location = -1;
		// Explore's globe is this one larger, so it faces where this one was turned to.
		_state.turn_globes(_view);
		_globe_turns_seen = _state.globe_turns;
		return true;
	}

	// Takes up a turn made on Explore's globe since this one last showed: true when it now faces elsewhere.
	bool follow_turns()
	{
		if (_globe_turns_seen == _state.globe_turns) return false;
		_globe_turns_seen = _state.globe_turns;
		if (!_state.globe_facing.is_valid() || _state.globe_facing == _view) return false;

		_view = _state.globe_facing;
		_view_is_user_set = true;
		_tex_invalid = true;
		_hover_location = -1;
		return true;
	}

	bool populate(const df::location_heat_map& summary, std::vector<map_location_area> locations)
	{
		invalidate_stale_language();

		for (auto& location : locations)
		{
			if (const auto found = _resolved_areas.find(area_key(location));
			    found != _resolved_areas.end() && found->second.has_same_photo_bounds(location))
			{
				const auto count = location.count;
				location = found->second;
				location.count = count;
			}
		}
		_state.map_locations(locations);
		const auto locations_changed = _locations != locations;
		const auto summary_changed = _summary.coordinates != summary.coordinates;
		if (locations_changed || summary_changed)
		{
			if (locations_changed)
			{
				_locations = std::move(locations);
				_representatives.clear();
				_thumbnail_requests.clear();
				if (!_locations.empty())
				{
					location_matrix_params params;
					params.projection = location_matrix_projection::location_heat_map;
					params.area_cell_span = _locations.front().cell_span;
					auto matrix = _state.item_index.build_location_matrix(params);
					for (auto& cell : matrix.cells)
					{
						_representatives.emplace(area_key(cell.index, params.area_cell_span),
						                         representative_item{cell.representative_path, {}});
					}
				}
				_hover_location = -1;
				frame_on_collection();
			}

			if (summary_changed)
			{
				_summary = summary;
				const auto dims = _surface_original->dimensions();
				core::assert_true(dims.cx * df::location_heat_map::map_height ==
				                  dims.cy * df::location_heat_map::map_width);

				const auto max_coord = *std::max_element(summary.coordinates.begin(), summary.coordinates.end());

				if (max_coord == 0)
				{
					_surface = _surface_original;
				}
				else
				{
					// 32768 floats is 128 KB, which is an eighth of the default stack and this runs inside a
					// UI-thread populate chain.
					std::vector<float> heat_strength(df::location_heat_map::map_width *
					                                     df::location_heat_map::map_height,
					                                 0.0f);
					const auto denominator = std::log1p(std::max(max_coord * 16u, 1u));

					for (auto heat_y = 1u; heat_y < df::location_heat_map::map_height - 1; ++heat_y)
					{
						for (auto heat_x = 1u; heat_x < df::location_heat_map::map_width - 1; ++heat_x)
						{
							const auto ym1 = (heat_y - 1) * df::location_heat_map::map_width;
							const auto y0 = heat_y * df::location_heat_map::map_width;
							const auto yp1 = (heat_y + 1) * df::location_heat_map::map_width;
							const auto value = summary.coordinates[ym1 + heat_x - 1] +
							                   summary.coordinates[ym1 + heat_x] * 2 +
							                   summary.coordinates[ym1 + heat_x + 1] +
							                   summary.coordinates[y0 + heat_x - 1] * 2 +
							                   summary.coordinates[y0 + heat_x] * 4 +
							                   summary.coordinates[y0 + heat_x + 1] * 2 +
							                   summary.coordinates[yp1 + heat_x - 1] +
							                   summary.coordinates[yp1 + heat_x] * 2 +
							                   summary.coordinates[yp1 + heat_x + 1];
							heat_strength[y0 + heat_x] = value == 0 ? 0.0f
							                                        : std::clamp(static_cast<float>(std::log1p(value) /
							                                                                        denominator),
							                                                     0.0f, 1.0f);
						}
					}

					auto surface = std::make_shared<core::surface>();
					const auto pixels = surface->alloc(dims, core::pixel_format::bgra8);

					if (!pixels)
					{
						// alloc records the requested extent before it asks for the memory, so a failed
						// surface still reports a full size - only the returned pointer says it is empty.
						_surface = _surface_original;
						_renderer.set_source(_surface);
						_tex_invalid = true;
						return true;
					}

					const auto heat_color = core::bgr(ui::style::colors.important_background) | 0xFF000000;
					memset(pixels, 0, surface->stride() * dims.cy);

					for (auto y = 0; y < dims.cy; ++y)
					{
						const auto map_line = std::bit_cast<const uint32_t*>(_surface_original->pixels_line(y));
						const auto surf_line = std::bit_cast<uint32_t*>(surface->pixels_line(y));
						const auto heat_y = static_cast<size_t>(y) * df::location_heat_map::map_height / dims.cy;
						for (auto x = 0; x < dims.cx; ++x)
						{
							const auto heat_x = static_cast<size_t>(x) * df::location_heat_map::map_width / dims.cx;
							const auto strength = heat_strength[heat_y * df::location_heat_map::map_width + heat_x];
							surf_line[x] = strength == 0.0f ? map_line[x]
							                                : core::lerp(map_line[x], heat_color, strength);
						}
					}

					_surface = std::move(surface);
				}

				_renderer.set_source(_surface);
				_tex_invalid = true;
			}
			return true;
		}

		return false;
	}

	void render(render::draw_context& dc, const pointi element_offset) const override
	{
		if (bounds.is_empty()) return;
		render_globe(dc, element_offset);
		const auto expand = expand_bounds(element_offset);
		if (_expand_hovered)
			dc.fill_ellipse(expand, core::color(ui::style::colors.dialog_selected_background, dc.colors.alpha * 0.9f));
		xdraw_icon(dc, icon_index::world, expand.inflate(-std::max(2, expand.width() / 5)),
		           core::color(ui::style::colors.view_text, dc.colors.alpha), {});
	}

private:
	void render_globe(render::draw_context& dc, const pointi element_offset) const
	{
		if (!_renderer.is_ready()) return;

		const auto logical_bounds = bounds.offset(element_offset);
		const auto extent = logical_bounds.extent();
		if (extent.cx < 4 || extent.cy < 4) return;

		if (!_tex)
		{
			const auto t = dc.create_texture();

			if (t)
			{
				_tex = t;
				_tex_invalid = true;
			}
		}

		if (!_tex) return;

		if (_tex_invalid || _rendered_extent != extent)
		{
			// The sphere is resampled only when the view or the size actually moved; a repaint
			// that changed neither redraws the texture it already has. The buffer is kept because a
			// drag re-renders on every frame and would otherwise allocate on every one of them.
			if (!_globe_surface || _globe_surface->dimensions() != extent)
			{
				_globe_surface = std::make_shared<core::surface>();

				if (!_globe_surface->alloc(extent, core::pixel_format::bgra8))
				{
					// A failed alloc still reports the requested extent, so the buffer has to be dropped
					// rather than left to be recognised as the right size on the next frame.
					_globe_surface.reset();
					return;
				}
			}

			const globe_projection local(_view, pointi(extent.cx / 2, extent.cy / 2),
			                             projection(element_offset).radius());

			if (_renderer.render(*_globe_surface, local))
			{
				_tex->update(_globe_surface);
				_rendered_extent = extent;
				_tex_invalid = false;
			}
		}

		dc.draw_texture(_tex, logical_bounds);

		if (_hover_location >= 0 && _hover_location < static_cast<int>(_locations.size()))
		{
			if (const auto at = location_to_view(_locations[_hover_location], element_offset))
			{
				const auto diameter = grab_radius();
				update_marker(dc, diameter);

				if (_marker_tex)
				{
					dc.draw_texture(_marker_tex, center_rect(sizei(diameter, diameter), at.value()), dc.colors.alpha);
				}
			}
		}
	}

public:
	sizei measure(render::measure_context& mc, const int width_limit) const override
	{
		// Square, and as wide as the pie above it: the pie is tilted and so shorter than it is wide,
		// but a sphere is not, and the two still have to line up on their width.
		const auto size = std::min(width_limit, core::round(sidebar_visualization_size * mc.scale_factor));
		return {size, size};
	}

	view_controller_ptr controller_from_location(ui::element_host& host, pointi loc, pointi element_offset,
	                                             hit_test_context& ctx) override;

	void hover(interaction_context& ic) override
	{
		if (_renderer.is_ready())
		{
			const auto logical_bounds = bounds.offset(ic.element_offset);
			const auto hovering = logical_bounds.contains(ic.loc) && !expand_bounds(ic.element_offset).contains(ic.loc);
			int hover_location = -1;

			if (hovering)
			{
				auto closest_distance = std::numeric_limits<int64_t>::max();

				// design.md targeting: the pointer has to be ON a marker. Picking the globally
				// nearest area made empty ocean hover -- and click through to -- whichever
				// cluster happened to be least far away, which is not a target the user chose.
				const auto grab = static_cast<int64_t>(grab_radius());
				const auto max_distance = grab * grab;
				const auto sphere = projection(ic.element_offset);

				for (auto i = 0u; i < _locations.size(); i++)
				{
					const auto at = sphere.project(_locations[i].position);
					if (!at) continue;

					const auto dx = static_cast<int64_t>(at->x - ic.loc.x);
					const auto dy = static_cast<int64_t>(at->y - ic.loc.y);
					const auto distance = dx * dx + dy * dy;

					if (distance <= max_distance && distance < closest_distance)
					{
						closest_distance = distance;
						hover_location = static_cast<int>(i);
					}
				}
			}

			if (_hover_location != hover_location)
			{
				_hover_location = hover_location;
				if (_hover_location != -1) resolve_area(_locations[_hover_location]);
				ic.redraw = true;
				_state.invalidate_view(view_invalid::tooltip);
			}
		}
	}

	void tooltip(view_hover_element& hover, const pointi loc, const pointi element_offset) const override
	{
		if (const auto expand = expand_bounds(element_offset); expand.contains(loc))
		{
			hover.elements->add(make_icon_element(icon_index::world, flex_item::no_break));
			hover.elements->add(std::make_unique<text_element>(tt.command_explore, render::font_face::title,
			                                                   render::text_style::multiline, flex_item::line_break));
			hover.elements->add(std::make_unique<text_element>(tt.sidebar_expand_globe, render::font_face::dialog,
			                                                   render::text_style::multiline, flex_item::new_line));
			add_shortcut_hint(hover, _state.find_command(commands::explore));
			hover.active_bounds = hover.window_bounds = expand;
			return;
		}

		if (_hover_location != -1)
		{
			hover.active_delay = bubble_delay::immediate;
			const auto& location = _locations[_hover_location];
			const auto name = display_name(location);

			// The gazetteer answers on a worker, so the first bubble for an area often has no
			// name yet. Saying how many items are here is true either way; formatting the
			// "close to {}" and "within {} of {}" sentences around a hole is not.
			const auto named = !name.empty();

			hover.elements->add(make_icon_element(icon_index::location, flex_item::no_break));
			hover.elements->add(
				std::make_unique<text_element>(named ? name : format_plural_text(tt.map_items_here_fmt, location.count),
			                                   render::font_face::title, render::text_style::multiline,
			                                   flex_item::line_break));

			if (const auto found = _representatives.find(area_key(location)); found != _representatives.end())
			{
				auto& representative = found->second;
				if (!representative.item)
				{
					const auto indexed = _state.item_index.find_item(representative.path);
					if (indexed.ft)
					{
						representative.item = std::make_shared<df::item_element>(representative.path, indexed);
					}
				}

				if (representative.item)
				{
					const auto surface = representative.item->thumbnail_surface();
					if (is_valid(surface))
					{
						hover.elements->add(
							std::make_unique<surface_element>(surface, 160, flex_item::center | flex_item::new_line));
					}
					else if (is_valid(representative.item->thumbnail()))
					{
						representative.item->stage_thumbnail_surface(_state._async, false, true);
					}
					else if (_thumbnail_requests.emplace(representative.path).second)
					{
						_state.item_index.queue_load_thumbnail(representative.item);
					}
				}
			}

			if (named)
			{
				hover.elements->add(
					std::make_unique<text_element>(str_format(tt.click_items_from_fmt.sv(), location.count, name),
				                                   render::font_face::dialog, render::text_style::multiline,
				                                   flex_item::new_line));

				// docs/locations.md#areas-become-places-with-a-radius: the action line states the search it will run,
				// including the radius, so the count on the map and the count after the click are never a surprise.
				hover.elements->add(std::make_unique<action_element>(
					str_format(tt.search_within_fmt.sv(), format_distance_km(location.search_radius_km()), name)));
			}
		}

		hover.active_bounds = hover.window_bounds = bounds.offset(element_offset);
		hover.horizontal = true;
	}

	void dispatch_event(const view_element_event& event) override
	{
		if (event.type == view_element_event_type::free_graphics_resources)
		{
			// The globe holds a full-size resample buffer as well as two textures, which is more
			// than the flat map ever did, so it answers the broadcast the app uses to shed them.
			_tex.reset();
			_marker_tex.reset();
			_globe_surface.reset();
			_rendered_extent = {};
			_tex_invalid = true;
			return;
		}

		if (event.type == view_element_event_type::invoke && _hover_location != -1)
		{
			// Navigating from the map changes the query only. Grouping and sorting are user-owned
			// presentation and are never reassigned as a side effect (design.md).
			_state.open(event.host, df::map_area_search(_locations[_hover_location]), {});
		}
	}

private:
	// What the location worker answers reaches the element only while it lives.
	platform::ui_scope _scope;
};

// Drags turn the globe; anything shorter than a few pixels is still a click on whatever marker is
// under the pointer. The sidebar scrolls by its scrollbar, so no direction has to be handed back.
// A release counts only while its own press is held: Escape lets go of it, and the release after a
// press that closed a menu never had one.
inline bool should_invoke_globe_release(const bool was_pressed, const bool was_turning, const bool release_in_bounds)
{
	return was_pressed && !was_turning && release_in_bounds;
}

class globe_rotate_controller final : public view_controller
{
	sidebar_map_element& _element;
	const pointi _element_offset;
	bool _tracking = false;
	bool _turned = false;

public:
	globe_rotate_controller(ui::element_host& host, sidebar_map_element& e, const pointi element_offset,
	                        const recti bounds) :
		view_controller(host, bounds), _element(e), _element_offset(element_offset)
	{
		_element.set_style_bit(view_element_style::hover, true, _host);
	}

private:
	void released() noexcept override
	{
		interaction_context ic{{-1, -1}, _element_offset, false};
		_element.hover(ic);
		_element.set_style_bit(view_element_style::hover, false, _host);
		invalidate();
	}

public:
	platform::cursor cursor() const override
	{
		return _tracking ? platform::cursor::hand_up : platform::cursor::hand_down;
	}

	bool on_event(const ui::controller_event& event) override
	{
		return ui::dispatch(
			event,
			[this](const ui::pointer_down_event& e)
		{
			if (e.button != platform::pointer_button::left) return;
			_tracking = true;
			_turned = false;
			_element.begin_drag();
			update_hover(e.loc);
			_host.invalidate(ui::host_invalid::tooltip);
		},
			[this](const ui::pointer_move_event& e)
		{
			_last_loc = e.loc;

			if (_tracking)
			{
				const auto drag = e.loc - _start_loc;
				if (std::abs(drag.x) > 2 || std::abs(drag.y) > 2) _turned = true;
				if (_element.drag_to(drag, _element_offset)) invalidate();
				return;
			}

			update_hover(e.loc);
		},
			[this](const ui::pointer_up_event& e)
		{
			if (e.button != platform::pointer_button::left) return;
			_last_loc = e.loc;
			const auto was_pressed = std::exchange(_tracking, false);
			const auto was_turning = _turned;
			update_hover(e.loc);
			_host.invalidate(ui::host_invalid::tooltip);

			// docs/locations.md#map-and-globe: a drag is never read as a click.
			if (should_invoke_globe_release(was_pressed, was_turning, _bounds.contains(e.loc)))
			{
				const view_element_event click{view_element_event_type::click, &_host};
				const view_element_event invoke{view_element_event_type::invoke, &_host};
				_element.dispatch_event(click);
				_element.dispatch_event(invoke);
			}
		},
			// A turn in progress is unwound to where the drag started, matching every other drag controller.
			// Without this Escape falls through to the view and unwinds the whole view mid-turn.
			[this](const ui::escape_event&) -> bool
		{
			if (!_tracking) return false;

			_tracking = false;
			_turned = false;
			_element.cancel_drag(_element_offset);
			invalidate();
			return true;
		});
	}

	void popup_from_location(view_hover_element& hover) override
	{
		if (!_tracking) _element.tooltip(hover, _last_loc, _element_offset);
	}

private:
	void update_hover(const pointi loc)
	{
		interaction_context ic{loc, _element_offset, _tracking};
		_element.hover(ic);
		if (ic.redraw) invalidate();
	}

	void invalidate() const { _host.frame().invalidate(_element.invalidate_bounds(_element_offset)); }
};

// The button in the sidebar globe's corner: Explore, which is this globe expanded beside the collection's timeline,
// facing where this one faces.
class globe_expand_controller final : public view_controller
{
	sidebar_map_element& _element;
	const pointi _element_offset;
	bool _pressed = false;

	void set_hovered(const bool hovered) const
	{
		if (_element.set_expand_hovered(hovered)) _host.frame().invalidate(_bounds);
	}

public:
	globe_expand_controller(ui::element_host& host, sidebar_map_element& element, const pointi element_offset,
	                        const recti bounds) :
		view_controller(host, bounds), _element(element), _element_offset(element_offset)
	{
	}

private:
	void released() noexcept override { set_hovered(false); }

public:
	platform::cursor cursor() const override { return platform::cursor::link; }

	bool on_event(const ui::controller_event& event) override
	{
		return ui::dispatch(event,
		                    [this](const ui::pointer_move_event& e)
		{
			_last_loc = e.loc;
			set_hovered(_bounds.contains(e.loc));
		},
		                    [this](const ui::pointer_down_event& e)
		{
			if (e.button != platform::pointer_button::left) return;
			_pressed = true;
		}, [this](const ui::pointer_up_event& e)
		{
			if (e.button != platform::pointer_button::left) return;
			const auto inside = _bounds.contains(e.loc);
			set_hovered(inside);
			if (std::exchange(_pressed, false) && inside) _element.expand();
		}, [this](const ui::escape_event&) -> bool { return std::exchange(_pressed, false); });
	}

	void popup_from_location(view_hover_element& hover) override
	{
		_element.tooltip(hover, _bounds.center(), _element_offset);
	}
};

inline view_controller_ptr sidebar_map_element::controller_from_location(ui::element_host& host, const pointi loc,
                                                                         const pointi element_offset,
                                                                         hit_test_context& ctx)
{
	if (!is_visible() || !bounds.contains(loc - element_offset)) return nullptr;

	if (const auto expand = expand_bounds(element_offset); ctx.occluded(expand))
		return std::make_unique<globe_expand_controller>(host, *this, element_offset, expand);

	return std::make_unique<globe_rotate_controller>(host, *this, element_offset, bounds.offset(element_offset));
}

class app_logo_element final : public view_element
{
	view_state& _state;
	// Its own copy: a view builds its title afresh each time it is asked, freeing the one it gave before.
	std::string _text{core::app_name()};
	render::font_face _font = render::font_face::title;
	render::text_style _text_style = render::text_style::single_line;
	bool _interactive = true;
	bool _show_plasma = true;
	double _logo_scale = 1.0;

	mutable plasma logo_plasma;
	mutable render::texture_ptr _plasma_tex;
	mutable render::texture_ptr _logo_tex;
	mutable sizei _plasma_extent;
	mutable bool _plasma_dirty = true;
	mutable int _logo_size = 0;
	core::color _logo_background_target;

public:
	app_logo_element(view_state& state, const render::font_face font = render::font_face::title,
	                 const bool interactive = true, const bool show_plasma = true, const double logo_scale = 1.0,
	                 const view_element_options& options = {}) noexcept :
		view_element(options | (interactive ? view_element_style::has_tooltip | view_element_style::can_invoke
	                                        : view_element_style::none)),
		_state(state), _font(font), _interactive(interactive), _show_plasma(show_plasma), _logo_scale(logo_scale)
	{
	}

	void text(const std::string_view t) { _text = t; }

	void render(render::draw_context& dc, const pointi element_offset) const override
	{
		const auto logical_bounds = bounds.offset(element_offset);
		render_background(dc, element_offset);

		auto logo_bounds = logical_bounds;
		logo_bounds.right = logo_bounds.left + logo_bounds.height();

		if (_show_plasma)
		{
			if (!_plasma_tex)
			{
				_plasma_tex = dc.create_texture();
				_plasma_dirty = true;
			}

			if (_plasma_tex)
			{
				_plasma_extent = logo_bounds.extent();
				if (_plasma_dirty)
				{
					logo_plasma.render(_plasma_tex, _plasma_extent);
					_plasma_dirty = false;
				}
				dc.draw_texture(_plasma_tex, logo_bounds, logo_bounds.extent());
			}
		}

		// Drawn at the exact size it is shown at, so it stays sharp at every scale factor. Over the
		// plasma the mark is inset so the backdrop reads as a border around it.
		const auto logo_box = std::min(logo_bounds.width(), logo_bounds.height());
		const auto logo_size = _show_plasma ? core::round(logo_box * 0.8) : logo_box;

		if (logo_size > 0 && (!_logo_tex || _logo_size != logo_size))
		{
			const auto t = _logo_tex ? _logo_tex : dc.create_texture();

			if (t)
			{
				const auto logo_surface = std::make_shared<core::surface>();

				if (logo_surface->alloc(logo_size, logo_size, core::pixel_format::bgra8))
				{
					fill_app_logo(*logo_surface);
					_logo_tex = t;
					_logo_tex->update(logo_surface);
					_logo_size = logo_size;
				}
			}
		}

		if (_logo_tex)
		{
			dc.draw_texture(_logo_tex, center_rect(_logo_tex->dimensions(), logo_bounds), _logo_tex->dimensions(),
			                dc.colors.alpha);
		}

		if (_show_plasma)
		{
			const auto plasma_border_clr = core::color(0.25f, 0.25f, 0.25f, 1.0f);
			const auto pad = core::round(1 * dc.scale_factor);
			dc.draw_border(logo_bounds, logo_bounds.inflate(pad), plasma_border_clr, plasma_border_clr);
		}

		if (!_text.empty())
		{
			auto text_bounds = logical_bounds;
			text_bounds.left = logo_bounds.right + dc.padding2;
			dc.draw_text(_text, text_bounds, _font, _text_style, core::color(dc.colors.foreground, dc.colors.alpha),
			             {});
		}
	}

	sizei measure(render::measure_context& mc, const int width_limit) const override
	{
		const auto logo_box = core::round((mc.text_line_height(_font) + mc.padding2) * _logo_scale);
		if (_text.empty())
		{
			const auto size = std::min(width_limit, logo_box);
			return {size, size};
		}
		const auto text_width_limit = std::max(0, width_limit - logo_box - mc.padding2);
		const auto text_extent = mc.measure_text(_text, _font, _text_style, text_width_limit);
		return {std::min(width_limit, logo_box + mc.padding2 + text_extent.cx), std::max(logo_box, text_extent.cy)};
	}

	void dispatch_event(const view_element_event& event) override
	{
		if (event.type == view_element_event_type::invoke && _interactive)
		{
			_state.invoke(commands::view_help);
		}
		else if (event.type == view_element_event_type::free_graphics_resources)
		{
			// app_frame calls this directly on the copy it owns. The About dialog's second instance
			// lives in a dialog's control list, which no broadcast walks, so this arm is what a route
			// to that instance would need rather than proof that one currently exists.
			free_graphics_resources();
		}
	}

	void tooltip(view_hover_element& hover, pointi loc, pointi element_offset) const override;

	view_controller_ptr controller_from_location(ui::element_host& host, const pointi loc, const pointi element_offset,
	                                             hit_test_context& ctx) override
	{
		if (!_interactive) return {};
		return default_controller_from_location(*this, host, loc, element_offset, ctx);
	}

	// Background work shows the plasma in colour; faded, it drifts only where drift is wanted.
	// When the texture is already allocated, updates it in place so the caller can redraw only the logo
	// rect without rebuilding the full window scene.
	bool step_plasma(const double time_now, const bool drift) const
	{
		if (!logo_plasma.step(time_now, df::jobs_running > 0, drift)) return false;
		if (_plasma_tex && !_plasma_extent.is_empty())
		{
			logo_plasma.render(_plasma_tex, _plasma_extent);
			_plasma_dirty = false;
		}
		else
		{
			_plasma_dirty = true;
		}
		return true;
	}

	bool can_redraw_plasma() const { return _plasma_tex != nullptr && !_plasma_extent.is_empty() && !_plasma_dirty; }

	bool plasma_is_active() const { return logo_plasma.is_active(); }

	bool hover(const bool value)
	{
		const auto changed = logo_plasma._hover != value;
		logo_plasma._hover = value;

		const auto previous = background_color;
		set_style_bit(view_element_style::hover, value);
		background_color = previous;
		cancel_background_animation();
		if (!changed) return false;

		if (value)
		{
			_logo_background_target = view_handle_color(false, true, false, true, true,
			                                            core::color(ui::style::colors.toolbar_background));

			if (core::is_alpha_zero(background_color.a))
			{
				background_color.r = _logo_background_target.r;
				background_color.g = _logo_background_target.g;
				background_color.b = _logo_background_target.b;
			}
		}
		else
		{
			_logo_background_target = background_color;
			_logo_background_target.a = 0.0f;
		}

		return true;
	}

	bool step_background() { return ui::step_color_alpha(background_color, _logo_background_target); }

	bool step_background_if_animations_disabled() { return render::animations_enabled() ? false : step_background(); }

	void free_graphics_resources() const
	{
		_plasma_tex.reset();
		_logo_tex.reset();
		_plasma_extent = {};
		_plasma_dirty = true;
		_logo_size = 0;
	}
};

// The sidebar beside Items' listing: drawn in the items view's frame, which it shares with the listing, and the host its
// elements answer to there for their repaints; the gestures over them are the frame's, which holds them. The items view
// owns it, and it refers to the host it is drawn in - the items view's, which outlives both - or to none, drawn alone
// as a test draws it.
class sidebar_host final : public view_host
{
public:
	view_state& _state;
	view_scroller _scroller;
	ui::element_host* const _embedded_host;
	recti _embedded_bounds;
	bool _has_focus = false;
	bool _show_indexing_control = false;
	bool _show_face_indexing_control = false;
	bool _show_face_switch = true;
	bool _is_detecting = false;
	int _last_indexing_perc = -1;

	std::unique_ptr<sidebar_indexing_element> _indexing_elements;
	std::unique_ptr<sidebar_indexing_element> _face_indexing;
	std::unique_ptr<sidebar_face_switch> _face_switch;
	std::unique_ptr<sidebar_face_row> _face_row;
	std::weak_ptr<const faces::overview> _face_overview;
	uint64_t _face_book_generation = 0;
	std::vector<sidebar_face_row::source> _top_people;
	std::unique_ptr<sidebar_file_type_element> _type_chart;
	std::unique_ptr<sidebar_history_element> _history_chart;
	std::unique_ptr<sidebar_map_element> _map;
	std::vector<sidebar_element*> _items;
	std::vector<sidebar_drive_element*> _drives;
	// Enumerating volumes calls GetVolumeInformation and GetDiskFreeSpaceEx per drive, either of which
	// blocks for as long as an unreachable network mapping takes to time out. Held so only a real drive
	// event pays that, not every rebuild the index asks for.
	platform::drives _drive_info;
	uint64_t _structural_request_id = 0;
	// The rows the factories built, kept so the chrome above them can change without rebuilding them.
	std::vector<view_element_ptr> _item_elements;
	std::vector<view_element*> _elements;
	// What its workers build comes back to the sidebar only while it lives.
	platform::ui_scope _scope;

	explicit sidebar_host(view_state& s, ui::element_host* const embedded_in = nullptr) :
		_state(s), _embedded_host(embedded_in)
	{
		core::assert_true(platform::is_ui_thread());

		_indexing_elements = std::make_unique<sidebar_indexing_element>(s, flex_item::stretch | flex_item::center |
		                                                                       view_element_style::important);
		_indexing_elements->padding(8);
		_face_indexing = std::make_unique<sidebar_indexing_element>(s, flex_item::stretch | flex_item::center, true);
		_face_indexing->padding(8);
		_face_switch = std::make_unique<sidebar_face_switch>(s);
		_face_row = std::make_unique<sidebar_face_row>(s);

		_type_chart = std::make_unique<sidebar_file_type_element>(s);
		_history_chart = std::make_unique<sidebar_history_element>(s);

		files ff;
		const auto surface = ff.image_to_surface(load_app_resource(app_resource::map_png));
		_map = std::make_unique<sidebar_map_element>(s, surface);

		// The three lit visuals are one group, so they carry one margin between them. Left on the
		// list's own spacing they sat as tight against each other as two rows of text do.
		for (view_element* const visual :
		     {static_cast<view_element*>(_type_chart.get()), static_cast<view_element*>(_map.get()),
		      static_cast<view_element*>(_history_chart.get())})
		{
			visual->margin = {0, visual_margin};
		}

		compose_elements();
	}

	// The sidebar borrows the items view's frame, so it is attached whether or not it is on screen:
	// counting, drive scans and index events run regardless of visibility. This answers the separate
	// question of whether a repaint or a relayout of that shared frame is worth asking for.
	static bool is_shown() { return setting.show_sidebar; }

	void layout_embedded(render::measure_context& mc, const recti bounds)
	{
		_embedded_bounds = bounds;
		_extent = bounds.extent();
		layout(mc);
	}

	void render_embedded(render::draw_context& dc)
	{
		dc.draw_rect(_embedded_bounds, core::color(ui::style::colors.sidebar_background, dc.colors.alpha));
		dc.clip_bounds(_embedded_bounds);
		on_window_paint(dc);
		dc.restore_clip();
	}

	bool can_scroll() const { return _scroller.can_scroll(); }

	// Faces where the globe was last turned, whichever globe turned it, as it shows again.
	void follow_globe_turns() const
	{
		if (_map->follow_turns()) invalidate();
	}

	void populate_file_types_and_dates() const
	{
		const auto histograms = _state.item_index.histograms();
		_type_chart->populate(histograms->_file_types);
		_history_chart->populate(histograms->_dates);
		invalidate();
	}

	// Which chrome sits above the rows, given the same rows. Kept apart from update_content so showing
	// or hiding one element does not rebuild every other element, its text layout and its count.
	void compose_elements()
	{
		core::assert_true(platform::is_ui_thread());

		_elements.clear();
		if (_show_indexing_control) _elements.emplace_back(_indexing_elements.get());
		if (setting.sidebar.show_total_items) _elements.emplace_back(_type_chart.get());
		if (setting.sidebar.show_world_map) _elements.emplace_back(_map.get());
		if (setting.sidebar.show_history) _elements.emplace_back(_history_chart.get());
		if (_show_face_switch) _elements.emplace_back(_face_switch.get());
		if (_show_face_indexing_control) _elements.emplace_back(_face_indexing.get());
		// While face search is off, the switch's line holds the Faces button the row would hold alone.
		if (!_show_face_switch) _elements.emplace_back(_face_row.get());

		for (const auto& e : _item_elements)
			if (e) _elements.emplace_back(e.get());
	}

	void update_content(std::vector<sidebar_element*> items, std::vector<sidebar_drive_element*> drives,
	                    std::vector<view_element_ptr> item_elements, std::vector<sidebar_face_row::source> top_people)
	{
		core::assert_true(platform::is_ui_thread());

		_items = std::move(items);
		_drives = std::move(drives);
		_item_elements = std::move(item_elements);
		_top_people = std::move(top_people);
		refresh_face_row();

		compose_elements();

		update_current_search();
		queue_update_predictions();
		layout();
	}

	// The scan blocks on unreachable volumes, so it stays off the UI thread and the rebuild waits for
	// the answer rather than the sidebar waiting for the scan on every unrelated invalidation.
	void populate_drives()
	{
		core::assert_true(platform::is_ui_thread());

		auto publish = _scope.guard([this](platform::drives drives)
		{
			_drive_info = std::move(drives);
			populate();
		});

		_state.queue_async(async_queue::sidebar, [publish = std::move(publish), &s = _state]
		{
			auto drives = platform::scan_drives();
			s.queue_ui([publish, drives = std::move(drives)]() mutable { publish(std::move(drives)); });
		});
	}

	// The structural tier: every element is recreated, which discards the text layout each one owns,
	// and update_content then asks for a fresh sum per row. Raise view_invalid::sidebar only for a
	// change to which rows exist - the cheaper tiers above cover everything else.
	void populate()
	{
		core::assert_true(platform::is_ui_thread());

		const auto histograms = _state.item_index.histograms();
		_type_chart->populate(histograms->_file_types);
		_history_chart->populate(histograms->_dates);
		if (_map->populate(histograms->_locations, histograms->map_locations(_map->cell_span()))) invalidate();

		search_items_by_key_t existing;
		const auto request_id = ++_structural_request_id;
		const search_item_factory::sidebar_config_snapshot config{setting.favorite_searches, setting.sidebar,
		                                                          setting.favorite_tags};

		for (const auto* const i : _items)
		{
			existing[i->key] = {i->summary, i->summary_known};
		}

		struct rebuild_result
		{
			std::vector<sidebar_element*> items;
			std::vector<sidebar_drive_element*> drives;
			std::vector<view_element_ptr> item_elements;
			std::vector<sidebar_face_row::source> top_people;
		};

		auto publish = _scope.guard([this, request_id, favorite_tags_only = config.sidebar.show_favorite_tags_only](
										const std::shared_ptr<rebuild_result>& built)
		{
			if (!should_publish_sidebar_structural_request(_structural_request_id, request_id))
			{
				return;
			}

			// The links run the window's commands, which are the UI thread's to look up.
			const auto link = [this](const std::string_view text, const commands id)
			{
				return std::make_unique<link_element>(text, _state.find_command(id), render::font_face::dialog,
				                                      render::text_style::multiline_center, flex_item::center);
			};

			built->item_elements.emplace_back(link(favorite_tags_only ? tt.command_all_tags : tt.command_favorite_tags,
			                                       commands::view_favorite_tags));
			built->item_elements.emplace_back(link(tt.customise_tags_title, commands::favorite_tags));
			built->item_elements.emplace_back(link(tt.command_customise, commands::options_sidebar));
			update_content(std::move(built->items), std::move(built->drives), std::move(built->item_elements),
			               std::move(built->top_people));
		});

		_state.queue_async(async_queue::sidebar,
		                   [publish = std::move(publish), &s = _state, existing, drive_info = _drive_info, config]
		{
			auto built = std::make_shared<rebuild_result>();
			constexpr search_item_factory f;
			// One listing of the index answers every row of this rebuild.
			search_counter counter(s.item_index);
			std::unordered_set<sidebar_element*> added_elements;

			auto add_elements = [&built, &added_elements](std::vector<search_item_ptr> items_to_add)
			{
				if (!items_to_add.empty() && !built->item_elements.empty())
					built->item_elements.emplace_back(std::make_unique<divider_element>());

				for (auto& i : items_to_add)
				{
					auto* const raw = i.get();
					if (raw && !added_elements.contains(raw))
					{
						added_elements.insert(raw);
						built->items.push_back(raw);
						built->item_elements.push_back(std::move(i));
					}
				}
			};

			if (config.sidebar.show_favorite_searches)
			{
				// The first section, so nothing stands before it; its headings stand between its rows.
				auto favorites = f.create_search_items(s, existing, config);
				search_item_factory::count_rows_in_place(s, counter, favorites.rows);
				added_elements.insert(favorites.rows.begin(), favorites.rows.end());
				built->items.insert(built->items.end(), favorites.rows.begin(), favorites.rows.end());
				for (auto& el : favorites.elements) built->item_elements.push_back(std::move(el));
			}

			if (config.sidebar.show_drives)
			{
				auto drives = f.create_drive_items(s, drive_info);
				if (!drives.empty() && !built->item_elements.empty())
					built->item_elements.emplace_back(std::make_unique<divider_element>());
				for (auto& d : drives)
				{
					built->drives.push_back(d.get());
					built->item_elements.push_back(std::move(d));
				}
			}

			if (config.sidebar.show_ratings)
			{
				add_elements(search_item_factory::count_rows(s, counter, f.create_ratings(s, existing), false));
			}

			if (config.sidebar.show_labels)
			{
				add_elements(search_item_factory::count_rows(s, counter, f.create_labels(s, existing), true));
			}

			if (config.sidebar.show_tags)
			{
				add_elements(search_item_factory::count_rows(s, counter, f.create_tags(s, existing, config), true));
			}

			// The people the files name with the most pictures, each shown by the largest region naming them: the
			// sidebar's faces where face search has not offered its own.
			auto people = search_item_factory::count_rows(s, counter, f.create_people(s, existing), true);
			for (const auto& person : people)
			{
				if (built->top_people.size() == sidebar_face_row::capacity) break;
				const auto name = std::string(person->title_layout.text);
				const auto path = person->summary.representative_path;
				rectd area;
				if (const auto md = s.item_index.find_item(path).metadata.load())
				{
					for (const auto& r : faces::unpack_regions(md->face_regions, md->dimensions(), md->orientation))
					{
						if (r.has_area() && core::icmp(r.name, name) == 0 &&
						    r.area.Width * r.area.Height > area.Width * area.Height)
							area = r.area;
					}
				}
				built->top_people.push_back({path, area, std::nullopt, name,
				                             static_cast<uint32_t>(person->summary.total_items().count), 0,
				                             df::search_t().with(prop::person, name).format_terms()});
			}
			add_elements(std::move(people));

			built->item_elements.emplace_back(std::make_unique<divider_element>());

			s.queue_ui([publish, built = std::move(built)]() mutable { publish(built); });
		});
	}

	void on_window_layout(render::measure_context& mc, const sizei extent, const bool is_minimized) override
	{
		if (!is_minimized)
		{
			_extent = extent;
			layout(mc);
		}
	}

	void on_window_paint(render::draw_context& dc) override
	{
		core::assert_true(platform::is_ui_thread());

		const auto offset = _scroller.scroll_offset();
		const auto logical_clip_bounds = dc.clip_bounds().offset(offset);

		for (const auto& e : _elements)
		{
			if (e->bounds.intersects(logical_clip_bounds))
			{
				e->render(dc, -offset);
			}
		}

		if (auto* const c = active_controller())
		{
			c->draw(dc);
		}

		_scroller.draw_scroll(dc);

		if (setting.show_debug_info && active_controller())
		{
			const auto c = core::color(1.0f, 0.0f, 0.0f, 1.0f);
			const auto pad = core::round(2 * dc.scale_factor);
			dc.draw_border(_controller_bounds, _controller_bounds.inflate(pad), c, c);
		}
	}

	void update_current_search() const
	{
		const auto current_search = _state.search();
		const auto current_search_text = current_search.text();

		for (const auto& i : _items)
		{
			const auto checked = i->search == current_search;

			if (i->is_style_bit_set(view_element_style::checked) != checked)
			{
				i->set_style_bit(view_element_style::checked, checked);
				invalidate();
			}
		}

		for (const auto& i : _drives)
		{
			const auto checked = i->_drive.name == current_search_text;

			if (i->is_style_bit_set(view_element_style::checked) != checked)
			{
				i->set_style_bit(view_element_style::checked, checked);
				invalidate();
			}
		}

		if (_history_chart->set_current_search(current_search)) invalidate();
	}

	// Named people, most pictures first, each shown by the overview's main portrait.
	void refresh_face_row()
	{
		const auto& face_search = _state.item_index.faces();
		const auto overview = face_search.is_enabled() ? face_search.current_overview() : nullptr;
		_face_overview = overview;
		_face_book_generation = face_search.book().generation();
		std::vector<sidebar_face_row::source> sources;

		if (overview && overview->store)
		{
			const auto& store = *overview->store;
			const auto roster = face_search.book().people();

			for (const auto& person : overview->people)
			{
				if (sources.size() == sidebar_face_row::capacity) break;
				if (person.samples.empty()) continue;

				// A rename can precede the next overview.
				auto name = person.name;
				if (const auto* const kept = roster->person(person.id)) name = kept->name;
				const auto face = person.samples.front();
				const auto search = df::search_t().with(prop::person, name).format_terms();
				const auto& run = store.run_of_face(face);
				sources.push_back({run.path, store.entry(face).bounds(),
				                   run.video ? std::optional(store.entry(face).time_ms) : std::nullopt, name,
				                   person.confirmed_pictures, static_cast<uint32_t>(person.suggested.size()), search});
			}
		}

		if (sources.empty() && face_search.is_enabled())
		{
			// A file can name people even if face detection has not located their faces. Never use
			// its thumbnail for a name explicitly corrected on that picture.
			const auto roster = face_search.book().people();
			for (const auto& p : _top_people)
			{
				if (overview && overview->file_name_contradicted(p.path, p.name)) continue;
				const auto name = roster->canonical_name(p.name);
				if (std::ranges::any_of(sources, [&](const auto& s) { return core::icmp(s.name, name) == 0; }))
					continue;
				auto& source = sources.emplace_back(p);
				source.name = name;
				source.search = df::search_t().with(prop::person, name).format_terms();
			}
		}
		_face_row->populate(std::move(sources));
	}

	void faces_changed()
	{
		const auto& faces = _state.item_index.faces();
		const auto show_switch = !faces.is_enabled();
		const auto show_progress = !show_switch && faces.progress().left() > 0;
		const auto overview = show_switch ? nullptr : faces.current_overview();
		if (show_switch != _show_face_switch || overview != _face_overview.lock() ||
		    _face_book_generation != faces.book().generation())
			refresh_face_row();
		if (_show_face_indexing_control != show_progress || _show_face_switch != show_switch)
		{
			_show_face_indexing_control = show_progress;
			_show_face_switch = show_switch;
			compose_elements();
			layout();
		}
		else if (show_progress) invalidate();
	}

	void queue_update_predictions()
	{
		// Every sum is an index query, and before the index reports init complete every one of them
		// answers zero for a collection that is not empty. Those answers are discarded at draw time, so
		// the pass is spent contending for the index locks with the thread still building the index.
		// Rows keep their loading affordance until the index can answer; each index phase that
		// completes asks for the counts again.
		if (!_state.item_index.is_init_complete()) return;

		static std::atomic_int version;
		core::cancel_token token(version);

		// Snapshot only the immutable query inputs per row (key, search, calc_sum) so the worker never touches
		// UI elements directly. Results are applied back on the UI thread by key.
		struct row_query
		{
			std::string key;
			df::search_t search;
			std::function<df::file_group_histogram(view_state& s, core::cancel_token token)> calc_sum;
		};

		auto queries = std::make_shared<std::vector<row_query>>();
		queries->reserve(_items.size());
		for (const auto* const i : _items) queries->push_back({i->key, i->search, i->calc_sum});

		// What the view shows, by path, so each row can say how many of those items it keeps. Folders are
		// left out: no row counts them.
		auto shown = std::make_shared<std::vector<core::file_path>>();
		shown->reserve(_state.display_items().size());

		for (const auto& i : _state.display_items()._items)
		{
			if (!i->is_folder()) shown->emplace_back(i->path());
		}

		// Every row from the search index, so each total is what clicking the row finds, published together because
		// together they take a few milliseconds; or each row's own sum, published as it is found. Either comes back to
		// the rows, by key, only while the sidebar lives.
		struct row_count
		{
			std::string key;
			df::file_group_histogram sum;
			std::optional<uint64_t> kept;
		};

		auto publish_counts = _scope.guard([this](const std::vector<row_count>& counts)
		{
			core::hash_map<std::string_view, sidebar_element*, core::ihash, core::ieq> by_key;
			by_key.reserve(_items.size());
			for (auto* const item : _items) by_key.emplace(item->key, item);

			for (const auto& c : counts)
			{
				if (const auto it = by_key.find(c.key); it != by_key.end())
				{
					it->second->summary_known = true;
					it->second->summary = c.sum;
					it->second->scoped_count = c.kept;
				}
			}

			invalidate();
		});

		auto publish_sum = _scope.guard([this](const std::string& key, const df::file_group_histogram& sum)
		{
			for (auto* const item : _items)
			{
				if (core::icmp(item->key, key) == 0)
				{
					item->summary_known = true;
					item->summary = sum;
					item->scoped_count.reset();
					break;
				}
			}
			invalidate();
		});

		_state.queue_async(async_queue::sidebar,
		                   [publish_counts = std::move(publish_counts), publish_sum = std::move(publish_sum),
		                    &s = _state, queries, token, shown, current_search = _state.search()]
		{
			core::scope_locked_inc slc(df::jobs_running);
			search_counter counter(s.item_index);

			if (counter.is_indexed())
			{
				std::vector<row_count> counts;
				counts.reserve(queries->size());
				const auto kept_items = shown->empty() ? search_kept_items{} : counter.make_kept_items(*shown);

				for (const auto& q : *queries)
				{
					if (token.is_cancelled()) return;

					auto& c = counts.emplace_back();
					c.key = q.key;
					c.sum = counter.count(q.search, token);

					// The row the view shows keeps everything it shows, which is not worth saying.
					if (!shown->empty() && q.search != current_search)
					{
						c.kept = counter.count_kept(q.search, kept_items, token);
					}
				}

				if (token.is_cancelled()) return;

				const auto prediction_count = counts.size();
				s.queue_ui([publish_counts, counts = std::move(counts), token]() mutable
				{
					if (!token.is_cancelled()) publish_counts(counts);
				});

				core::trace(std::format("Sidebar update {} predictions from the search index", prediction_count));
				return;
			}

			int update_count = 0;

			for (const auto& q : *queries)
			{
				if (q.calc_sum)
				{
					const auto sum = q.calc_sum(s, token);

					if (!token.is_cancelled())
					{
						update_count += 1;

						s.queue_ui([publish_sum, key = q.key, sum, token]() mutable
						{
							if (!token.is_cancelled()) publish_sum(key, sum);
						});
					}
				}
			}

			core::trace(std::format("Sidebar update {} predictions", update_count));
		});
	}
	// The host the gestures over the sidebar answer to: the frame it is drawn in, which holds them, so one acting on a
	// row goes as the row goes; the sidebar itself, drawn alone.
	ui::element_host& gesture_host() { return _embedded_host ? *_embedded_host : *this; }

	view_controller_ptr controller_from_location(const pointi loc, hit_test_context& ctx) override
	{
		core::assert_true(platform::is_ui_thread());

		if (_scroller.can_scroll() && ctx.occluded(_scroller.scroll_bounds()))
		{
			return std::make_unique<scroll_controller>(gesture_host(), _scroller, _scroller.scroll_bounds());
		}

		const auto offset = -_scroller.scroll_offset();

		for (auto* const e : _elements)
		{
			auto controller = e->controller_from_location(gesture_host(), loc, offset, ctx);
			if (controller) return controller;
		}

		return nullptr;
	}

	// The rows and the chrome above them, where the scroll puts them.
	void visit_elements(core::function_ref<void(view_element&, pointi)> visit) override
	{
		const auto offset = -_scroller.scroll_offset();
		for (auto* const e : _elements)
			if (e) visit(*e, offset);
	}

	// What is under the pointer moved: the gesture there is found again - by the frame the sidebar is drawn in, which
	// holds it, or by the sidebar drawn alone.
	void find_gesture_again(const pointi loc)
	{
		if (_embedded_host) _embedded_host->invalidate(ui::host_invalid::controller);
		else update_controller(loc);
	}

	// What can be done with the row under a point, for the menu a right-click there opens: open it, as a click does;
	// for a row that is one folder, or a drive, review its faces, show it in the file browser, copy its path or show
	// its properties; and for a tag's row, rename the tag or take it off everywhere it is. None for anything but a row.
	// The menu's commands can outlast the sidebar, so opening the row does nothing once it has gone.
	std::vector<ui::command_ptr> row_commands(const pointi loc)
	{
		const auto offset = -_scroller.scroll_offset();

		for (auto* const e : _elements)
		{
			if (!e->is_visible() || !e->bounds.offset(offset).contains(loc)) continue;

			std::function<void()> open;
			core::folder_path folder;
			// docs/design.md#a-tag-everywhere: a tag's row, and how many items its count says hold the tag, while known.
			std::string tag;
			std::optional<uint64_t> tag_count;

			if (const auto* const row = dynamic_cast<const sidebar_element*>(e))
			{
				open = _scope.guard([this, search = row->search] { _state.open(this, search, {}); });
				if (row->search.selectors().size() == 1) folder = row->search.selectors().front().folder();

				if (row->key.starts_with("t:"))
				{
					tag = row->key.substr(2);
					if (row->summary_known) tag_count = row->summary.total_items().count;
				}
			}
			else if (const auto* const drive = dynamic_cast<const sidebar_drive_element*>(e))
			{
				open = _scope.guard([this, name = drive->_drive.name] { _state.open(this, name); });
				folder = core::folder_path(drive->_drive.name);
			}
			else
			{
				return {};
			}

			std::vector<ui::command_ptr> result;
			const auto add = [&result](const icon_index icon, const std::string_view text, std::function<void()> invoke)
			{
				auto c = std::make_shared<ui::command>();
				c->icon = icon;
				c->text = text;
				c->invoke = std::move(invoke);
				result.emplace_back(std::move(c));
			};

			add(icon_index::open_one, tt.command_open, std::move(open));

			if (!folder.is_empty())
			{
				// docs/faces.md#96-a-folders-faces: Faces, with Unknown limited to the folder and its subfolders.
				result.emplace_back(make_review_faces_command(_state, folder));
				add(icon_index::none, tt.command_show_in_file_browser,
				    [folder] { platform::show_in_file_browser(folder); });
				add(icon_index::edit_copy, tt.command_edit_copy_item_path,
				    [folder] { platform::set_clipboard(folder.text()); });
				add(icon_index::document_information, tt.command_file_properties,
				    [folder] { platform::show_file_properties({}, {folder}); });
			}

			// Each opens Tags on the items holding the tag across the collection, listing what it changes before
			// anything is written. A tag no item holds - a favourite not yet used - has nothing to change.
			if (!tag.empty() && tag_count.value_or(1) > 0)
			{
				add(icon_index::rename, tt.tag_rename_everywhere,
				    [&s = _state, tag] { s._events.open_tag_review(tag, true); });

				if (tag_count)
				{
					add(icon_index::remove2,
					    format_plural_text(tt.tag_remove_from_fmt, static_cast<int64_t>(*tag_count)),
					    [&s = _state, tag] { s._events.open_tag_review(tag, false); });
				}
			}

			return result;
		}

		return {};
	}

	bool element_wheel(const pointi loc, const int delta)
	{
		const auto offset = -_scroller.scroll_offset();
		for (const auto& element : _elements)
		{
			if (element->is_visible() && element->wheel(loc, offset, delta))
			{
				find_gesture_again(loc);
				return true;
			}
		}
		return false;
	}

	bool on_event(const ui::frame_event& event) override
	{
		return ui::dispatch_or(event, [this](const ui::frame_event& e) {
			return view_host::on_event(e);
		}, [this](const ui::wheel_event& e) -> bool { return on_wheel(e); }, [this](const ui::focus_changed_event& e) {
			focus_changed(e.has_focus, e.child);
		}, [this](const ui::tick_event&) { tick(); }, [this](const ui::dpi_changed_event&) { dpi_changed(); });
	}

	bool on_wheel(const platform::wheel_event& e)
	{
		if (e.axis != platform::wheel_axis::vertical) return false;
		if (element_wheel(e.loc, e.delta)) return true;
		_scroller.offset(*this, 0, -(e.delta / 2));
		const auto handled = _scroller.can_scroll();
		find_gesture_again(e.loc);
		return handled;
	}

	void layout() const
	{
		if (is_shown())
		{
			frame().layout();
			frame().invalidate();
		}
	}

	// Its own repaint, beside the host's invalidate(ui::host_invalid), which it would otherwise hide.
	using view_host::invalidate;

	void invalidate() const
	{
		if (is_shown())
		{
			frame().invalidate();
		}
	}

	void invalidate_element(const view_element& /*e*/) override { invalidate(); }

	void layout(render::measure_context& mc)
	{
		core::assert_true(platform::is_ui_thread());

		constexpr auto x_padding = 4;
		const auto embedded = !_embedded_bounds.is_empty();
		const auto scroll_padding = embedded || _scroller.can_scroll() ? mc.scroll_width : x_padding;
		const auto layout_padding = sizei{0, core::round(mc.padding1 / mc.scale_factor)};
		auto avail_bounds = embedded ? _embedded_bounds : recti(_extent);
		avail_bounds.left += x_padding;       // -(mc.baseline_snap / 2);
		avail_bounds.right -= scroll_padding; // -(mc.baseline_snap / 2);

		flex_container_layout column;
		column.direction = flex_direction::column;
		column.wrap = flex_wrap::no_wrap;
		column.align_items = flex_align::start;
		column.padding = layout_padding;
		const auto content_extent = layout_flex_elements(_elements, mc, avail_bounds, column);

		const auto host_bounds = embedded ? _embedded_bounds : recti(_extent);
		const recti scroll_bounds{host_bounds.right - scroll_padding,
		                          embedded ? host_bounds.top + host_bounds.height() / 2 : host_bounds.top,
		                          host_bounds.right, host_bounds.bottom};
		const recti client_bounds{host_bounds.left, host_bounds.top, host_bounds.right - scroll_padding,
		                          host_bounds.bottom};
		_scroller.layout({client_bounds.width(), content_extent.cy + mc.padding2}, client_bounds, scroll_bounds);
	}

	static int preferred_width(render::measure_context& mc)
	{
		const auto extent = mc.measure_text("Documents", render::font_face::dialog, render::text_style::single_line,
		                                    200);
		return core::mul_div(extent.cx, 5, 2);
	}

	void focus_changed(const bool has_focus, ui::control* /*child*/)
	{
		core::trace(std::format("Sidebar navigation_controls::focus {}", has_focus));

		_has_focus = has_focus;
		invalidate();
	}

	bool _is_active = true;

	void tick()
	{
		if (is_shown() && frame().is_visible())
		{
			const auto is_indexing = _state.item_index.indexing > 0;
			const auto is_detecting = _state.item_index.detecting > 0;

			if (_show_indexing_control != is_indexing)
			{
				// One element joins or leaves the head of the list; the rows below it are unchanged.
				_show_indexing_control = is_indexing;
				compose_elements();
				layout();
			}

			if (_is_detecting != is_detecting)
			{
				_is_detecting = is_detecting;
				frame().invalidate(_indexing_elements->bounds);
			}

			if (_show_indexing_control)
			{
				const auto perc = calc_indexing_perc(_state.item_index.indexing_progress());

				if (_last_indexing_perc != perc)
				{
					_last_indexing_perc = perc;
					invalidate();
				}
			}
			else
			{
				_last_indexing_perc = -1;
			}
		}
	}

	ui::frame& frame() const override { return _embedded_host ? _embedded_host->frame() : ui::no_frame(); }

	ui::frame& owner() override { return _embedded_host ? _embedded_host->owner() : ui::no_frame(); }

	void controller_changed() override { _state.invalidate_view(view_invalid::tooltip); }

	// bounds are this frame's; the menu opens where they are on the screen, as the view frame's do.
	void track_menu(const recti bounds, const std::vector<ui::command_ptr>& commands) override
	{
		auto& f = frame();
		_state.track_menu(f, bounds.offset(f.client_to_screen({})), commands);
	}

	void invalidate_view(const view_invalid invalid) override { _state.invalidate_view(invalid); }

	void dpi_changed()
	{
		core::assert_true(platform::is_ui_thread());

		broadcast_event({view_element_event_type::dpi_changed, this});

		if (is_shown())
		{
			frame().layout();
			frame().invalidate();
		}
	}

	// The globe, the pie and the calendar each cache a texture, so the sidebar has to answer the
	// app-wide broadcasts the views answer - a hidden sidebar still holds them. The three are owned for
	// the life of the sidebar and compose_elements only decides which are drawn, so the broadcast walks
	// the members: routing it through _elements would leave a chart the user switched off holding a
	// texture belonging to a device that no longer exists, with no way for it ever to be told.
	void broadcast_event(const view_element_event& event) const
	{
		core::assert_true(platform::is_ui_thread());

		if (_indexing_elements) _indexing_elements->dispatch_event(event);
		_face_indexing->dispatch_event(event);
		_face_switch->dispatch_event(event);
		_face_row->dispatch_event(event);
		if (_type_chart) _type_chart->dispatch_event(event);
		if (_map) _map->dispatch_event(event);
		if (_history_chart) _history_chart->dispatch_event(event);

		for (const auto& e : _item_elements)
		{
			e->dispatch_event(event);
		}
	}
};
