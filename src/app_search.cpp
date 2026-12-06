// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The address box. Search editing, focus, Enter, Cancel and accepting a prediction, and
// the auto-complete that ranks history, recent folders, tags, index vocabulary, occasions and scoped values
// (tag:, with:, original:, ...) on the auto-complete worker, counting what each finds through the search index,
// before publishing them to the prediction list. Matching items supply next-term refinements;
// person rows can receive a cached thumbnail crop after publication.

#include "pch.h"

#include "app_text.h"

#include "model_location.h"
#include "model_index.h"
#include "model_faces_search.h"
#include "model.h"
#include "model_db.h"

#include "ui_dialog.h"

#include "app.h"
#include "view_items.h"

#include <utility>

#include "app_match.h"

namespace
{
	// Plain data built on the auto-complete worker so no UI element is created off the UI thread and no
	// reference to search_auto_complete crosses onto the worker.
	struct search_candidate
	{
		bool is_folder = false;
		core::folder_path folder;
		std::string text;
		std::string lead;
		std::string label;
		std::string person_name;
		ui::match_highlights highlights;
		int weight = 0;
		icon_index icon = icon_index::search;
		std::optional<uint64_t> count;
		bool drop_when_empty = false;

		std::string edit_text() const
		{
			if (is_folder) return core::combine2(auto_complete_lead(lead), df::quote_path_term(folder.text()));
			return core::combine2(auto_complete_lead(lead), text);
		}
	};

	struct search_portrait_job
	{
		uint32_t face = 0;
		core::file_path path;
		rectd area;
		size_t row_index = 0;
		platform::borrowed<text_match> row;
		df::const_image_ptr thumb;
		core::const_surface_ptr tile;
	};
}

class search_auto_complete final : public ui::complete_strategy_t
{
	view_state& _state;
	// Writes accepted text back into the native address bar.
	std::function<void(std::string)> _set_text;
	std::function<void()> _repaint;
	std::weak_ptr<const faces::overview> _portrait_overview;
	core::hash_map<uint32_t, core::const_surface_ptr> _portraits;
	df::string_counts _known;
	platform::borrowed<ui::auto_complete_match> _selected;
	std::shared_ptr<std::atomic_uint64_t> _search_generation = std::make_shared<std::atomic_uint64_t>(0);
	// Raised by each keystroke on the UI thread, which stops the counting a superseded pass is doing.
	std::shared_ptr<std::atomic_int> _count_version = std::make_shared<std::atomic_int>(0);
	// Declared last so callbacks from workers stop before any member is destroyed.
	platform::ui_scope _scope;

	// Long enough for the search index to count a keystroke's predictions, short enough that a
	// collection it cannot answer never holds up the list.
	static constexpr int64_t prediction_count_budget_us = 40'000;

public:
	std::string no_results_message() override { return std::string(tt.type_to_search); }

	~search_auto_complete() override
	{
		++*_search_generation;
		++*_count_version;
	}

	void clear() override
	{
		++*_search_generation;
		++*_count_version;
		_known.clear();
		_selected = nullptr;
	}

	search_auto_complete(view_state& s, std::function<void(std::string)> set_text, std::function<void()> repaint) :
		_state(s), _set_text(std::move(set_text)), _repaint(std::move(repaint))
	{
		resize_to_show_results = true;
		auto_select_first = true;
		max_predictions = 25u;
	}

	void initialise(std::function<void(ui::auto_complete_results)> /*complete*/) override
	{
		_selected = nullptr;
		_known.clear();
		_state.history.count_strings(_known, 1);
		_state.recent_folders.count_strings(_known, 1);
		_state.recent_tags.count_strings(_known, 1, "#");
		_state.recent_tags.count_strings(_known, 1);
		if (!setting.write_folder.empty()) ++_known[core::cache(setting.write_folder)];

		for (const auto& ks : prop::key_scopes())
		{
			++_known[core::cache(std::format("with:{}", ks.scope))];
			++_known[core::cache(std::format("without:{}", ks.scope))];
		}
	}

	static int calc_auto_complete_word_weight(const index_state::auto_complete_word& word,
	                                          const df::string_counts& known)
	{
		auto result = 1 + std::min(word.occurrences, 10);
		const auto found = known.find(word.text);
		if (found != known.end()) result += found->second;
		return result;
	}

	static int calc_auto_complete_word_weight(const index_state::auto_complete_folder& path,
	                                          const std::string_view query, const df::string_counts& known)
	{
		auto result = 1;
		const auto found = known.find(path.path.text());
		if (found != known.end()) result += found->second;
		if (core::icmp(path.path.name().sv(), query) == 0) result += 5;
		return result;
	}

	static search_candidate make_text_candidate(std::string text, std::string lead, ui::match_highlights highlights,
	                                            const int weight = 1, const icon_index icon = icon_index::search)
	{
		search_candidate c;
		c.text = std::move(text);
		c.lead = std::move(lead);
		c.highlights = std::move(highlights);
		c.weight = weight;
		c.icon = icon;
		return c;
	}

	static search_candidate make_folder_candidate(const core::folder_path folder, std::string lead = {},
	                                              ui::match_highlights highlights = {}, const int weight = 1)
	{
		search_candidate c;
		c.is_folder = true;
		c.folder = folder;
		c.lead = std::move(lead);
		c.highlights = std::move(highlights);
		c.weight = weight;
		return c;
	}

	// A suggestion drawn from the collection's own words, tags, places and properties, offered only
	// when it finds something.
	static search_candidate vocabulary_match(std::string text, std::string lead, ui::match_highlights highlights,
	                                         const int weight, const icon_index icon)
	{
		auto result = make_text_candidate(std::move(text), std::move(lead), std::move(highlights), weight, icon);
		result.drop_when_empty = true;
		return result;
	}

	// What choosing a prediction searches for. Read without asking the file system, because a path
	// on a share that has gone away would hold the list until the network gave up.
	static std::optional<df::search_t> prediction_search(const search_candidate& match)
	{
		if (match.is_folder && core::is_empty(match.lead))
		{
			df::search_t result;
			result.add_selector(core::item_selector(match.folder));
			return result;
		}

		auto result = df::search_t::parse_without_probing(match.edit_text());
		if (result.is_empty()) return std::nullopt;
		return result;
	}

	// Ten times as many items is worth the same step in rank wherever it starts.
	static int count_rank(const uint64_t count)
	{
		return static_cast<int>(std::lround(8.0 * std::log10(1.0 + static_cast<double>(count))));
	}

	// Each prediction says how many items it finds. One that finds more ranks above one of its kind that
	// finds fewer, and one drawn from the collection's vocabulary that finds nothing is left out. Only
	// the search index is asked, within a budget, and a newer keystroke stops the pass, so a prediction
	// left uncounted keeps its place rather than waiting on a scan. Answers false for a superseded pass.
	static bool count_predictions(std::vector<search_candidate>& found, const std::atomic_uint64_t& current_generation,
	                              const uint64_t search_generation, const bool rank, const core::cancel_token& token,
	                              search_counter& counter)
	{
		// Likeliest first, so the budget is spent where it decides the most, and each text counted once.
		std::ranges::stable_sort(found, [](const auto& a, const auto& b) { return a.weight > b.weight; });

		core::hash_set<std::string, core::ihash, core::ieq> seen;
		std::erase_if(found, [&seen](const auto& candidate) { return !seen.emplace(candidate.edit_text()).second; });

		const auto deadline = core::now_us() + prediction_count_budget_us;

		for (auto& match : found)
		{
			if (current_generation != search_generation || token.is_cancelled()) return false;
			if (core::now_us() > deadline) break;

			if (const auto search = prediction_search(match))
			{
				match.count = counter.try_count_items(*search, token);
			}
		}

		if (current_generation != search_generation || token.is_cancelled()) return false;

		std::erase_if(found, [](const auto& match) { return match.drop_when_empty && match.count == 0u; });

		if (rank)
		{
			for (auto& match : found)
			{
				if (match.count) match.weight += count_rank(*match.count);
			}

			std::ranges::stable_sort(found, [](const auto& a, const auto& b) { return a.weight > b.weight; });
		}

		return true;
	}

	// Issue #157: complete the value part of a scoped token (tag: / # / @ / with: / without:)
	// from the matching vocabulary, so e.g. "tag:do" suggests tags starting with "do" and
	// "with:ex" suggests property scopes. Runs on the auto_complete worker thread. Returns
	// true if it produced scope-specific suggestions (which are ranked above generic matches).
	static constexpr int scope_weight = 20;

	static void add_person_completions(const index_state& index, const df::search_scope_completion& scope,
	                                   std::vector<search_candidate>& found, const size_t limit)
	{
		for (const auto& person : index.auto_complete_people(scope.value, limit))
		{
			const auto text = scope.format(person.text);
			constexpr auto offset = "person:\""sv.size();
			auto highlights = person.highlights;
			for (auto& h : highlights) h.offset += static_cast<uint32_t>(offset);
			// The face book can know a name before the next overview is ready to count its pictures.
			auto row = make_text_candidate(text, scope.lead, std::move(highlights),
			                               scope_weight + std::min(person.occurrences, 20), icon_index::person);
			row.person_name = person.text;
			if (!found.empty() && core::icmp(found.front().edit_text(), row.edit_text()) == 0)
			{
				if (!found.front().is_folder) found.front().person_name = person.text;
			}
			found.emplace_back(std::move(row));
		}
	}
	static constexpr int literal_query_weight = 1000;

	static bool add_scope_completions(index_state& index, const df::search_scope_completion& scope,
	                                  std::vector<search_candidate>& found, const size_t max_results)
	{
		if (scope.kind == df::search_scope_kind::none) return false;
		if (scope.kind == df::search_scope_kind::tag && !scope.lead.empty())
		{
			std::vector<std::string> context_tags;
			for (const auto part : core::split(scope.lead, true))
			{
				if (part.size() > 1 && part.front() == '#') context_tags.emplace_back(part.substr(1));
			}

			for (const auto& word : index.auto_complete_tag_companions(context_tags, scope.value, max_results))
			{
				found.emplace_back(vocabulary_match(word.text, scope.lead, word.highlights,
				                                    scope_weight + std::min(word.occurrences, 20), icon_index::tag));
			}
		}

		if (scope.kind == df::search_scope_kind::with || scope.kind == df::search_scope_kind::without)
		{
			// with: / without: -> property scope names
			for (const auto& ks : prop::key_scopes())
			{
				if (found.size() >= max_results) break;
				if (scope.value.empty() || core::starts(ks.scope, scope.value))
				{
					found.emplace_back(vocabulary_match(scope.format(ks.scope), scope.lead, ui::match_highlights{},
					                                    scope_weight, search_icon(scope.format(ks.scope))));
				}
			}
		}
		else if (scope.kind == df::search_scope_kind::location)
		{
			// docs/locations.md#location-search: a location scope completes from the gazetteer, and the candidate
			// is already the canonical term so committing it runs the search it displays.
			for (const auto& loc : index.auto_complete_locations(scope.value, max_results, scope.level))
			{
				if (found.size() >= max_results) break;
				found.emplace_back(vocabulary_match(scope.format(loc.text), scope.lead, loc.highlights,
				                                    scope_weight + std::min(loc.occurrences, 20),
				                                    icon_index::location));
			}
		}
		else if (scope.kind == df::search_scope_kind::person)
		{
			// docs/faces.md#8-searching: the names the collection holds, most pictures first. The highlights are
			// moved past the scope the committed text leads with.
			add_person_completions(index, scope, found, found.size() < max_results ? max_results - found.size() : 0);
		}
		else
		{
			// tag: / # -> tag names ("#tag"); @ -> media groups ("@group")
			for (const auto& w : index.auto_complete_words(scope.vocab_query(), max_results))
			{
				if (found.size() >= max_results) break;
				found.emplace_back(vocabulary_match(scope.format(w.text), scope.lead, w.highlights, scope_weight,
				                                    scope.kind == df::search_scope_kind::tag
				                                        ? icon_index::tag
				                                        : search_icon(scope.format(w.text))));
			}
		}

		return !found.empty();
	}

	// What an occasion covers, after its name: "taken 24-26 December".
	static std::string_view occasion_days(const df::occasion_type occasion)
	{
		switch (occasion)
		{
		case df::occasion_type::christmas: return tt.occasion_christmas_days.sv();
		case df::occasion_type::christmas_eve: return tt.occasion_christmas_eve_days.sv();
		case df::occasion_type::new_year: return tt.occasion_new_year_days.sv();
		case df::occasion_type::easter:
		case df::occasion_type::orthodox_easter: return tt.occasion_easter_days.sv();
		case df::occasion_type::none: break;
		}

		return {};
	}

	static constexpr int occasion_weight = 25;

	// docs/design.md#navigation-and-search: the occasions whose names, in English or the interface's language, begin
	// with what is being typed - a plain word of two letters or more, or the value after a date scope - each offered
	// as a date term saying what it covers and how many years hold items taken then. Answers true when a date scope's
	// value was completed, which nothing else is offered in place of.
	static bool add_occasion_completions(const std::string& query, const std::string& lead, const std::string& language,
	                                     std::vector<search_candidate>& found, search_counter& counter,
	                                     const core::cancel_token& token)
	{
		const auto active = std::string_view(query).substr(std::min(lead.size(), query.size()));
		auto scope = tt.query_original.sv();
		auto row_lead = lead;
		std::vector<df::occasion_name> occasions;
		auto date_scoped = false;

		if (const auto colon = active.find(':'); colon != std::string_view::npos)
		{
			const auto* const key = prop::from_prefix(active.substr(0, colon));
			const auto is_date_scope = key == prop::created_exif || key == prop::created_utc || key == prop::modified;
			if (!is_date_scope || core::is_path(active)) return false;

			auto typed = active.substr(colon + 1);
			// A name of two words is typed inside the quote it is written in.
			if (!typed.empty() && (typed.front() == '"' || typed.front() == '\'')) typed.remove_prefix(1);
			scope = active.substr(0, colon);
			occasions = df::occasions_named_from(typed, language);
			date_scoped = true;
		}
		else
		{
			// A space typed after a word starts the next term rather than finishing a name.
			if (query.empty() || core::is_white_space(query.back())) return false;

			const auto plain = [](const std::string_view text)
			{
				return text.size() >= 2 && text.find_first_of("#@-!\"'") == std::string_view::npos &&
				       !core::is_path(text);
			};

			// The whole query first, so a name of two words is offered as it is typed: "new ye".
			if (const auto whole = core::trim(query); plain(whole))
			{
				occasions = df::occasions_named_from(whole, language);
				if (!occasions.empty()) row_lead.clear();
			}

			if (occasions.empty() && !lead.empty() && plain(active))
			{
				occasions = df::occasions_named_from(active, language);
			}
		}

		for (const auto& occasion : occasions)
		{
			if (token.is_cancelled()) break;

			auto row = vocabulary_match(df::format_occasion_term(scope, core::to_lower(occasion.name)), row_lead, {},
			                            occasion_weight, icon_index::time);
			auto label = std::format("{} \u00b7 {}", occasion.name, occasion_days(occasion.occasion));

			if (const auto search = df::search_t::parse_without_probing(row.edit_text()); !search.is_empty())
			{
				if (const auto years = counter.try_count_years(search, token); years && *years > 0)
				{
					label = std::format("{} \u00b7 {}", label, format_plural_text(tt.occasion_years_fmt, *years));
				}
			}

			row.label = row_lead.empty() ? std::move(label) : auto_complete_lead(row_lead) + label;
			found.emplace_back(std::move(row));
		}

		return date_scoped && !occasions.empty();
	}

	// Resolve the representative on the completion worker. The popup is published before any SQLite
	// or decode work, and a missing cached thumbnail never triggers a read of the original picture.
	static std::vector<search_portrait_job> portrait_jobs(const faces::overview_ptr& overview,
	                                                      const std::vector<search_candidate>& found)
	{
		std::vector<search_portrait_job> jobs;
		if (!overview || !overview->store) return jobs;
		for (size_t i = 0; i < found.size(); ++i)
		{
			const auto& row = found[i];
			if (row.is_folder || row.person_name.empty()) continue;
			const auto* person = overview->find_person(row.person_name);
			if (!person || person->samples.empty()) continue;
			// Cut from a picture's cached thumbnail, which a face found in a video is not on.
			const auto sample = std::ranges::find_if(person->samples, [&overview](const uint32_t f)
			{ return !overview->store->run_of_face(f).video; });
			if (sample == person->samples.end()) continue;
			const auto face = *sample;
			jobs.push_back(
				{face, overview->store->run_of_face(face).path, overview->store->entry(face).bounds(), i, {}, {}, {}});
			if (jobs.size() == 5) break;
		}
		return jobs;
	}

	void load_portraits(const faces::overview_ptr& overview, std::vector<search_portrait_job> jobs,
	                    const uint64_t generation)
	{
		if (overview != _state.item_index.faces().current_overview()) return;
		if (_portrait_overview.lock() != overview)
		{
			_portraits.clear();
			_portrait_overview = overview;
		}
		std::erase_if(jobs, [&](const auto& j)
		{
			const auto cached = _portraits.find(j.face);
			if (cached == _portraits.end()) return false;
			if (auto* const row = j.row.get()) row->portrait = cached->second;
			return true;
		});
		if (jobs.empty()) return;

		auto& async = _state._async;
		auto apply_portraits = _scope.guard([this, generation](const std::vector<search_portrait_job>& decoded)
		{
			if (_search_generation->load() != generation ||
			    _portrait_overview.lock() != _state.item_index.faces().current_overview())
				return;
			bool changed = false;
			for (const auto& j : decoded)
			{
				if (!j.tile) continue;
				if (_portraits.size() >= 32) _portraits.erase(_portraits.begin());
				_portraits[j.face] = j.tile;
				if (auto* const row = j.row.get())
				{
					row->portrait = j.tile;
					changed = true;
				}
			}
			if (changed && _repaint) _repaint();
		});

		async.queue_database(
			[&async, apply_portraits = std::move(apply_portraits), version = _count_version,
		     token = core::cancel_token::current(*_count_version), jobs = std::move(jobs)](const database& db) mutable
		{
			for (auto& j : jobs)
			{
				if (token.is_cancelled()) return;
				j.thumb = db.load_thumbnail(j.path).thumb;
			}
			async.queue_async(async_queue::thumbnail_decode, [&async, apply_portraits = std::move(apply_portraits),
			                                                  version, token, jobs = std::move(jobs)]() mutable
			{
				files ff;
				for (auto& j : jobs)
				{
					if (token.is_cancelled()) return;
					if (is_valid(j.thumb))
						j.tile = faces::cut_tile(ff.image_to_surface(j.thumb, {256, 256}, false, token,
						                                             decode_intent::thumbnail),
						                         j.area, 40);
				}
				async.queue_ui([apply_portraits = std::move(apply_portraits), jobs = std::move(jobs)]
				{ apply_portraits(jobs); });
			});
		});
	}

	void search(const std::string& query, std::function<void(ui::auto_complete_results)> complete) override
	{
		const auto search_generation = ++*_search_generation;
		const auto generation_counter = _search_generation;
		const auto known = std::make_shared<const df::string_counts>(_known);
		// Taken here, on the UI thread, so this keystroke stops any counting the last one is still doing.
		const core::cancel_token count_token(*_count_version);

		// The active search and the recent-search list are UI-thread owned and are mutated by
		// view_state::open while a prediction is still running, so snapshot them here.
		const auto current_search_text = _state.search().text();
		auto recents_snapshot = _state.recent_searches.items();
		std::ranges::reverse(recents_snapshot);
		const auto recents = std::make_shared<const std::vector<std::string>>(std::move(recents_snapshot));
		// The language occasions are offered in, read where it is changed.
		const auto language = setting.language;
		const auto max_results = max_predictions;
		auto complete_ui = ui_owned(_state._async, std::make_shared<std::function<void(ui::auto_complete_results)>>(
													   std::move(complete)));
		auto deliver = _scope.guard(
			[this, complete_ui = std::move(complete_ui), search_generation](std::vector<search_candidate> found,
		                                                                    const faces::overview_ptr& overview,
		                                                                    std::vector<search_portrait_job> jobs)
		{
			if (_search_generation->load() != search_generation) return;

			ui::auto_complete_results results;
			results.reserve(found.size());
			for (auto& c : found)
			{
				if (c.is_folder)
				{
					auto row = std::make_unique<folder_match>(*this, c.folder, std::move(c.lead),
					                                          std::move(c.highlights), c.weight);
					row->count = c.count;
					row->drop_when_empty = c.drop_when_empty;
					results.emplace_back(std::move(row));
				}
				else
				{
					auto row = std::make_unique<text_match>(*this, std::move(c.text), std::move(c.lead),
					                                        std::move(c.highlights), c.weight, c.icon);
					row->count = c.count;
					row->drop_when_empty = c.drop_when_empty;
					row->person_name = std::move(c.person_name);
					row->label = std::move(c.label);
					results.emplace_back(std::move(row));
				}
			}

			// Borrow each portrait target on the UI thread before handing ownership to the list.
			for (auto& j : jobs)
			{
				if (j.row_index < results.size()) j.row = dynamic_cast<text_match*>(results[j.row_index].get());
			}

			(*complete_ui)(std::move(results));
			if (_search_generation->load() == search_generation)
				load_portraits(overview, std::move(jobs), search_generation);
		});

		_state._async.queue_async(async_queue::auto_complete,
		                          [&state = _state, deliver = std::move(deliver), generation_counter, known, recents,
		                           current_search_text, query, search_generation, count_token, language, max_results]
		{
			if (*generation_counter != search_generation || count_token.is_cancelled()) return;
			std::vector<search_candidate> found;
			search_counter counter(state.item_index);

			const auto query_parts = core::split(query, true);
			const auto trimmed_query = core::trim(query);
			bool scoped = false;

			if (!query.empty())
			{
				found.emplace_back(make_text_candidate(query, std::string{}, ui::match_highlights{},
				                                       literal_query_weight, search_icon(query)));
			}

			if (query_parts.empty() || core::icmp(query, current_search_text) == 0)
			{
				// Recent searches are arbitrary query text, so only the ones that really are
				// paths may be presented (and normalized) as folders.
				for (const auto& recent : *recents)
				{
					// Only a folder that is there is presented as a folder; one that has gone
					// stays a recent query. A network location is not checked: confirming
					// it could wait out a dropped share with every prediction queued behind.
					const auto folder_is_offered = core::is_path(recent) &&
					                               (platform::is_network_location(core::folder_path(recent)) ||
					                                platform::exists(core::folder_path(recent)));

					if (folder_is_offered)
					{
						found.emplace_back(make_folder_candidate(core::folder_path(recent)));
					}
					else
					{
						found.emplace_back(
							make_text_candidate(recent, std::string{}, ui::match_highlights{}, 1, search_icon(recent)));
					}
				}
			}
			else
			{
				const auto scope = df::classify_search_scope(query);
				scoped = add_scope_completions(state.item_index, scope, found, max_results);
				if (!scoped)
				{
					scoped = add_occasion_completions(query, scope.lead, language, found, counter, count_token);
				}
				if (!core::trim(scope.lead).empty() && !core::is_path(trimmed_query))
				{
					const auto base = df::search_t::parse_without_probing(scope.lead);
					for (const auto& word :
					     counter.refinements(base, std::string_view(query).substr(scope.lead.size()), count_token))
						found.emplace_back(vocabulary_match(word.text, scope.lead, {}, 40, search_icon(word.text)));
					const auto fragment = std::string_view(query).substr(scope.lead.size());
					if (!scoped && !fragment.empty() && !core::is_white_space(fragment.front()) &&
					    fragment.find_first_of(":-!\"'") == fragment.npos)
					{
						auto person = scope;
						person.kind = df::search_scope_kind::person;
						person.value = fragment;
						add_person_completions(state.item_index, person, found, 4);
					}
				}

				if (found.size() < max_results && core::is_path(core::trim(query)))
				{
					core::folder_path folder(query);

					if (!platform::exists(folder))
					{
						folder = folder.parent();
					}

					const core::item_selector selector(folder);

					for (const auto& fi : platform::select_folders(selector, setting.show_hidden))
					{
						ui::match_highlights m;
						auto path = folder.combine(fi.name);

						if (find_auto_complete(query_parts, path.text(), true, m))
						{
							found.emplace_back(make_folder_candidate(path, {}, std::move(m), 10));
						}
					}
				}

				if (!scoped && found.size() < max_results)
				{
					const auto found_folders = state.item_index.auto_complete_folders(query, 6);

					for (const auto& path : found_folders)
					{
						found.emplace_back(make_folder_candidate(path.path, {}, path.highlights,
						                                         calc_auto_complete_word_weight(path, query, *known)));
					}
				}

				if (!scoped && found.size() < max_results)
				{
					// More than are shown: counting ranks them, and drops those that lead nowhere.
					const auto found_words = state.item_index.auto_complete_words(query, 12);

					for (const auto& word : found_words)
					{
						found.emplace_back(vocabulary_match(word.text, std::string{}, word.highlights,
						                                    calc_auto_complete_word_weight(word, *known),
						                                    icon_index::search));
					}
				}

				if (!scoped && query_parts.size() == 1 && !trimmed_query.empty() && trimmed_query.front() != '#' &&
				    trimmed_query.front() != '@')
				{
					for (const auto& word : state.item_index.auto_complete_words(std::format("#{}", trimmed_query), 8))
					{
						found.emplace_back(vocabulary_match(word.text, std::string{}, word.highlights,
						                                    15 + std::min(word.occurrences, 10), icon_index::tag));
					}

					// A kind is asked for by its `@` word, which a plain word beginning one is offered: "pano" offers
					// @panorama, "hd" @hdr and "commo" @commodore. One letter would offer too many.
					if (trimmed_query.size() >= 2)
					{
						for (const auto& word :
						     state.item_index.auto_complete_words(std::format("@{}", trimmed_query), 4))
						{
							if (!core::starts(word.text, "@")) continue;
							found.emplace_back(vocabulary_match(word.text, std::string{}, word.highlights,
							                                    15 + std::min(word.occurrences, 10),
							                                    search_icon(word.text)));
						}
					}
				}

				// docs/locations.md#location-search: a bare place name is the most guessable spelling and the most
				// broadest one, because a plain text search also sees names, faces and metadata. The
				// completion offers the narrower `loc:` term too, and a multi-word name such as
				// "new york" has to be offered too or the vocabulary is unreachable for half the
				// places that need it.
				if (!scoped && !trimmed_query.empty() && trimmed_query.front() != '#' && trimmed_query.front() != '@' &&
				    !core::is_path(trimmed_query))
				{
					df::search_scope_completion person;
					person.kind = df::search_scope_kind::person;
					person.value = trimmed_query;
					add_person_completions(state.item_index, person, found, 5);

					for (const auto& location : state.item_index.auto_complete_locations(trimmed_query, 5))
					{
						found.emplace_back(vocabulary_match(location.text, std::string{}, location.highlights,
						                                    12 + std::min(location.occurrences, 10),
						                                    icon_index::location));
					}
				}
			}

			if (!scoped && found.size() < max_results && query_parts.size() > 1)
			{
				const auto query_back = query_parts.back();
				const auto lead_text = query.substr(0, query.rfind(query_back));
				const auto found_words = state.item_index.auto_complete_words(query_back, max_results);

				// Counted with the terms before them, so a word that finds nothing alongside them
				// is not offered whatever it finds alone.
				for (const auto& word : found_words)
				{
					found.emplace_back(vocabulary_match(word.text, lead_text, word.highlights,
					                                    calc_auto_complete_word_weight(word, *known),
					                                    icon_index::search));
				}

				if (found.size() < max_results)
				{
					const auto found_folders = state.item_index.auto_complete_folders(query_back, max_results);

					for (const auto& path : found_folders)
					{
						found.emplace_back(make_folder_candidate(path.path, lead_text, path.highlights,
						                                         calc_auto_complete_word_weight(path, query, *known)));
					}
				}
			}

			if (found.size() < max_results && !query.empty() && core::is_white_space(query.back()))
			{
				std::vector<std::string> context_tags;
				for (const auto part : query_parts)
				{
					if (part.size() > 1 && part.front() == '#') context_tags.emplace_back(part.substr(1));
				}

				for (const auto& word : state.item_index.auto_complete_tag_companions(context_tags, {}, 8))
				{
					found.emplace_back(vocabulary_match(word.text, query, word.highlights,
					                                    30 + std::min(word.occurrences, 20), icon_index::tag));
				}

				if (found.size() < max_results)
				{
					for (const auto& word : *known)
					{
						found.emplace_back(
							make_text_candidate(std::string(word.first), query, ui::match_highlights{}, word.second));
					}
				}

				if (found.size() < max_results)
				{
					const auto found_groups = state.item_index.auto_complete_words("@", max_results);

					for (const auto& word : found_groups)
					{
						found.emplace_back(vocabulary_match(word.text, query, word.highlights,
						                                    calc_auto_complete_word_weight(word, *known),
						                                    icon_index::search));
					}
				}

				if (found.size() < max_results)
				{
					const auto found_tags = state.item_index.auto_complete_words("#", max_results);

					for (const auto& word : found_tags)
					{
						found.emplace_back(vocabulary_match(word.text, query, word.highlights,
						                                    calc_auto_complete_word_weight(word, *known),
						                                    icon_index::tag));
					}
				}
			}

			if (found.size() < max_results)
			{
				for (const auto& k : *known)
				{
					if (core::starts(k.first, trimmed_query) && found.size() < max_results)
					{
						found.emplace_back(make_text_candidate(std::string(k.first), std::string{}, {}));
					}
				}
			}

			// Rank higher-weight suggestions first (literal query, contextual/scoped values, exact/recent
			// matches), then by how many items each finds, preserving discovery order for equal weights.
			// Recent searches keep their order: how recent a search is, is why it is offered.
			const auto showing_recents = query_parts.empty() || core::icmp(query, current_search_text) == 0;

			if (!count_predictions(found, *generation_counter, search_generation, !showing_recents, count_token,
			                       counter))
			{
				return;
			}

			if (found.size() > max_results) found.resize(max_results);
			const auto overview = state.item_index.faces().current_overview();
			auto jobs = portrait_jobs(overview, found);
			state.queue_ui(
				[deliver = std::move(deliver), found = std::move(found), overview, jobs = std::move(jobs)]() mutable
			{ deliver(std::move(found), overview, std::move(jobs)); });
		});
	}

	void selected(ui::auto_complete_match* const i, const select_type st) override
	{
		// Clearing must be honoured: otherwise a stale suggestion survives the next keystroke and
		// Enter would run it instead of what the user typed.
		if (!i)
		{
			_selected = nullptr;
			return;
		}

		auto text = i->edit_text();

		if (st == select_type::arrow)
		{
			_set_text(text);
		}

		if (st == select_type::click || st == select_type::double_click)
		{
			_state.open({}, std::move(text));
			_state._events.focus_view();
		}

		_selected = i;
	}

	ui::auto_complete_match* selected() const override { return _selected.get(); }
};

std::unique_ptr<ui::complete_strategy_t> make_search_auto_complete(view_state& state,
                                                                   std::function<void(std::string)> set_text,
                                                                   std::function<void()> repaint)
{
	return std::make_unique<search_auto_complete>(state, std::move(set_text), std::move(repaint));
}

void app_frame::hide_search_predictions()
{
	if (_search_completes && _search_predictions_frame)
	{
		_search_completes->clear();
		_search_predictions_frame->frame().show(false);
	}
}

void app_frame::focus_search(const bool has_focus)
{
	if (_search_has_focus != has_focus)
	{
		_search_has_focus = has_focus;

		if (!_search_predictions_frame)
		{
			ui::frame_style style;
			style.no_focus = true;
			style.colors = {ui::style::colors.toolbar_background, ui::style::colors.view_text,
			                ui::style::colors.view_selected_background};

			_search_predictions_frame = std::make_unique<ui::list_frame>();
			_search_predictions_frame->init(window(), *_search_completes, style);
		}

		if (_search_has_focus)
		{
			_search_session.begin(_search_edit->text());
			_search_completes->initialise([&p = _search_predictions_frame](ui::auto_complete_results results)
			{ p->show_results(std::move(results)); });
			_search_predictions_frame->selected(nullptr, ui::complete_strategy_t::select_type::init);
			_search_predictions_frame->search({});
			_search_predictions_frame->frame().window_bounds(calc_search_popup_bounds(), true);
		}
		else
		{
			const auto outcome = _search_session.end();
			if (outcome.set_edit_text) set_search_edit_text(outcome.edit_text);
			hide_search_predictions();
		}
	}
}

void app_frame::search_enter()
{
	const auto* const selected = _search_completes ? _search_completes->selected() : nullptr;
	const auto text = _search_session.commit(selected != nullptr, selected ? selected->edit_text() : std::string_view{},
	                                         _search_edit->text());
	_state.open(&body(), text);
	focus_view();
}

void app_frame::cancel_search_edit()
{
	const auto outcome = _search_session.escape();

	if (outcome.set_edit_text) set_search_edit_text(outcome.edit_text);

	if (outcome.select_first_completion && _search_predictions_frame)
	{
		const auto& results = _search_predictions_frame->results();
		_search_predictions_frame->selected(results.empty() ? nullptr : results.front().get(),
		                                    ui::complete_strategy_t::select_type::init);
	}

	if (outcome.close_popup) hide_search_predictions();
	if (outcome.focus_view) focus_view();
}

bool app_frame::search_accept_selected()
{
	// Tab-completion: fill the address bar with the highlighted suggestion (without running
	// the search) and refresh predictions so the completed token can be extended further.
	const auto sel = _search_completes ? _search_completes->selected() : nullptr;
	const auto outcome = _search_session.accept(sel != nullptr, sel ? sel->edit_text() : std::string_view{});

	if (!outcome.handled) return false;

	if (outcome.set_edit_text) set_search_edit_text(outcome.edit_text);
	if (outcome.refresh_completions && _search_predictions_frame) _search_predictions_frame->search(outcome.edit_text);
	return true;
}

void app_frame::set_search_edit_text(const std::string_view text)
{
	_search_edit->text(text);
}

void app_frame::preview_search_prediction(const std::string& text)
{
	_search_session.preview();
	set_search_edit_text(text);
}

void app_frame::init_search()
{
	_search_completes = make_search_auto_complete(_state, [this](const std::string& text)
	{ preview_search_prediction(text); }, [this]
	{
		if (_search_predictions_frame) _search_predictions_frame->frame().invalidate();
	});
}
