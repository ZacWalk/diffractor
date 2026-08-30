// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: File indexing engine. Scans folders, extracts metadata, keeps the in-memory item
// collection and answers queries over it - from the search index (model_search_index.cpp) where it is
// current, scanning only folders changed since it was read - and reads that index on its own queue.
// Reads films, episodes and shows from file and folder names, and fills what a video's tags leave out
// from them as items load. Keeps the visible thumbnail plan, whose sources one thread reads and a few
// decode. Duplicate prediction and presence live in model_index_duplicates.cpp; the summary and its
// vocabulary in model_index_summary.cpp.

#include "pch.h"

#include "model_index.h"
#include "model_index_internal.h"
#include "model_db.h"
#include "model_explore.h"
#include "model_faces_search.h"
#include "model_locations.h"
#include "model_property.h"
#include "model.h"
#include "metadata.h"
#include "util_crash_files_db.h"
#include "util_text.h"

/////////////////////////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////////////////////////

constexpr auto max_folders_to_index = 100000;

// A row written before the quarter turns were stored carries the first hash alone. Reporting it as
// unhashed asks for the other three, rather than leaving a rotated copy permanently unrecognisable.
static df::picture_hashes_ptr picture_hashes_from_db(const crypto::phash_rotations& rotations)
{
	if (rotations[0] == 0) return nullptr;
	if (rotations[0] == crypto::phash_declined) return df::make_picture_hashes(rotations);

	const auto complete = std::ranges::all_of(rotations, [](const uint64_t h) { return crypto::phash_is_usable(h); });
	return complete ? df::make_picture_hashes(rotations) : nullptr;
}

df_assert_pod(core::file_path);
df_assert_pod(df::file_group_histogram);
df_assert_pod(search_presence_mask);
df_assert_pod(key_val);
df_assert_movable(df::index_file_item);
df_assert_movable(folder_scan_item);
df_assert_movable(index_state::query_item);
df_assert_movable(index_state::item_scan_request);
df_assert_movable(index_state::thumbnail_result);
df_assert_movable(index_state::validate_folder_result);

static_assert(sizeof(search_presence_mask) == 4);
static_assert(sizeof(core::file_path) == sizeof(core::cached) * 2);
static_assert(sizeof(key_val) == sizeof(core::cached) * 2);

// Every query walks these fields once per candidate. A type that outgrows a machine word makes
// std::atomic fall back to a lock, which x64 hides for 16 bytes and ARM64 does not, so a widened
// field would turn the hot index record into a contended mutex rather than fail here.
static_assert(std::atomic<core::date_t>::is_always_lock_free);
static_assert(std::atomic<df::duplicate_info>::is_always_lock_free);
static_assert(std::atomic<search_presence_mask>::is_always_lock_free);

std::function<void(core::folder_path folder, int attempt)> test_after_validate_folder_snapshot;

/////////////////////////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////////////////////////

struct query_items_result
{
	// Folders whose names match are listed beside the items.
	static constexpr bool lists_folders = true;

	index_state::query_item_results results;

	void match_item(const core::file_path id, const df::index_file_item& file, const df::search_result& match)
	{
		results.push_back({index_state::query_item_kind::file, id, file, {}, {}, match});
	}

	void match_folder(const folder_path folder_path, const df::index_folder_item_ptr& folder)
	{
		results.push_back({index_state::query_item_kind::folder, {}, {}, folder_path, folder, {}});
	}

	// A document the search index matched. One term answers with what it matched in, as the matcher does;
	// several answer as their combination, which is all the matcher says of them either.
	void match_doc(const df::search_index& index, const uint32_t doc, const df::search_matcher& matcher)
	{
		const auto& file = index.file(doc);
		const auto& folder = index.folders()[index.doc_folder(doc)];
		const auto& terms = matcher.search().terms();
		const auto match = terms.size() == 1
		                       ? matcher.match_term(folder.path.text(), file, index.metadata(doc), terms.front())
		                       : df::search_result{df::search_result_type::match_multiple};

		core::assert_true(match.is_match());

		if (match.is_match())
		{
			results.push_back(
				{index_state::query_item_kind::file, folder.path.combine_file(file.name), file, {}, {}, match});
		}
	}
};

struct count_items_result
{
	static constexpr bool lists_folders = false;

	df::file_group_histogram summary;

	void match_item(const core::file_path id, const df::index_file_item& file, const df::search_result& /*match*/)
	{
		summary.record(file, id);
	}

	static void match_folder(const folder_path /*folder_path*/, const df::index_folder_item_ptr& /*folder*/) {}

	void match_doc(const df::search_index& index, const uint32_t doc, const df::search_matcher&)
	{
		const auto& file = index.file(doc);
		summary.record(file, index.path(doc), df::thumbnail_representative_rank(file, index.metadata(doc)));
	}
};

// How many, and nothing more: no sizes, no representative picture.
struct tally_items_result
{
	static constexpr bool lists_folders = false;

	df::file_group_histogram summary;

	void match_item(const core::file_path, const df::index_file_item& file, const df::search_result&)
	{
		summary.record(file);
	}

	static void match_folder(const core::folder_path, const df::index_folder_item_ptr&) {}

	void match_doc(const df::search_index& index, const uint32_t doc, const df::search_matcher&)
	{
		summary.record(index.file(doc));
	}
};

// The years of what a search finds, by the Original date a date term compares each item by.
struct years_of_items_result
{
	static constexpr bool lists_folders = false;

	std::set<int> years;

	void add(const df::index_file_item& file, const prop::item_metadata* const md)
	{
		const auto taken = df::date_term_keys_of(df::date_parts_prop::original, file, md).original;
		if (taken.is_valid()) years.insert(taken.date().year);
	}

	void match_item(const core::file_path, const df::index_file_item& file, const df::search_result&)
	{
		const auto md = file.metadata.load();
		add(file, md.get());
	}

	static void match_folder(const core::folder_path, const df::index_folder_item_ptr&) {}

	void match_doc(const df::search_index& index, const uint32_t doc, const df::search_matcher&)
	{
		add(index.file(doc), index.metadata(doc));
	}
};

// The paths of what a search finds.
struct paths_of_items_result
{
	static constexpr bool lists_folders = false;

	core::unique_paths paths;

	void match_item(const core::file_path path, const df::index_file_item&, const df::search_result&)
	{
		paths.emplace(path);
	}

	static void match_folder(const core::folder_path, const df::index_folder_item_ptr&) {}

	void match_doc(const df::search_index& index, const uint32_t doc, const df::search_matcher&)
	{
		paths.emplace(index.path(doc));
	}
};

// A related search written as text - typed, or restored from a favorite or saved search -
// carries only the path, so every field the relation axes compare is recovered from the
// index before any matching happens. Files outside the collection fall back to the path.
static const df::search_t& resolve_related(const df::search_t& search, const index_state& state, df::search_t& storage)
{
	if (!search.has_related())
	{
		// NOLINTNEXTLINE(bugprone-return-const-ref-from-parameter): the caller's search outlives the result
		return search;
	}

	const auto path = search.related().path;
	const auto load_index_facts = [](df::related_info& r, const df::index_file_item& found)
	{
		r.name = found.name;
		r.size = found.size;
		r.file_created = found.file_created;
		r.ft = found.ft;
		r.crc32c = found.crc32c.load();
		const auto duplicates = found.duplicates.load();
		r.group = duplicates.group;
		r.exact_group = found.exact_duplicate_group.load();
		r.duplicate_grade = duplicates.grade;
		r.duplicate_crowded = duplicates.same_picture_crowded;

		if (const auto hashes = found.phash.load())
		{
			r.phash = hashes->rotations;
		}

		const auto md = found.metadata.load();

		if (md)
		{
			r.gps = md->coordinate;
			r.metadata_created = md->created();
			r.dimensions = md->dimensions();
			r.album = md->album;
			r.album_artist = md->album_artist;
			r.show = md->show;
			r.season = md->season;
			r.episode = md->episode;
			r.disk = md->disk;
			r.track = md->track;
		}
	};

	if (search.related().is_loaded)
	{
		// The snapshot was taken when the command ran, but duplicate grouping is recomputed behind it
		// and perceptual groups are anchored, so the direct pair evidence is refreshed from the index.
		const auto found = state.find_item(path);

		if (!found.ft)
		{
			// NOLINTNEXTLINE(bugprone-return-const-ref-from-parameter): the caller's search outlives the result
			return search;
		}

		df::related_info r = search.related();
		load_index_facts(r, found);

		storage = search;
		storage.related(r);
		return storage;
	}

	const auto found = state.find_item(path);

	df::related_info r;
	r.path = path;

	if (found.ft)
	{
		load_index_facts(r, found);
	}
	else
	{
		r.name = core::cache(path.name());
		r.ft = files::file_type_from_name(path);
	}

	r.is_loaded = true;

	storage = search;
	storage.related(r);
	return storage;
}

// docs/design.md#navigation-and-search: the copy sets a duplicates: term's folder holds a member of and that have a
// member outside it too - a set's count is its size across the collection, so more of it than the folder holds is a
// copy elsewhere - handed to the matcher, which cannot ask the index itself.
static void resolve_copy_groups(df::search_matcher& matcher, const df::search_t& search, const index_items& index)
{
	for (const auto& term : search.terms())
	{
		if (term.type != df::search_term_type::duplicate || term.text.empty()) continue;

		core::hash_map<uint32_t, std::pair<uint32_t, uint32_t>> here;
		core::hash_set<uint32_t> groups;

		if (const auto folder = index.find(core::folder_path(term.text)); folder && folder->is_in_collection)
		{
			for (const auto& file : folder->files)
			{
				const auto duplicates = file.duplicates.load();
				if (duplicates.group == 0 || duplicates.count < 2) continue;

				auto& [members, size] = here[duplicates.group];
				++members;
				size = duplicates.count;
			}
		}

		for (const auto& [group, counts] : here)
		{
			if (counts.second > counts.first) groups.emplace(group);
		}

		matcher.copy_groups(term.text, std::move(groups));
	}
}

template <typename T>
static void iterate_items(const df::search_t& search_in, T& results, index_state& state, core::cancel_token token,
                          index_items& index, bool refresh_from_file_system, bool show_sidecars,
                          index_state::search_context* context = nullptr)
{
	df::search_t resolved_related;
	const auto& search = resolve_related(search_in, state, resolved_related);

	df::search_matcher matcher(search, core::utc_now().to_days(), &state.locations(), state.faces().book().people());
	resolve_copy_groups(matcher, search, index);

	const auto now = core::utc_now();
	const auto& selectors = search.selectors();
	const auto has_selector = !selectors.empty();
	const auto has_related = search.has_related();

	// A related search answers with the closest matches on each axis, so its results are collected
	// and ranked here rather than reported as they are found. Counting shares this path so a count
	// can never disagree with the set the same search displays.
	struct related_payload
	{
		df::index_file_item file;
		df::search_result match;
	};

	df::related_collector<related_payload> related_slots;

	// Two selectors can name overlapping trees - `folders_scanned` only stops one selector walking a
	// folder twice - and a file matched by both is still one file. The set is only paid for when
	// there is more than one selector to overlap, and folders cannot repeat within a single walk.
	core::unique_paths emitted;
	core::unique_folders emitted_folders;
	const auto selectors_can_overlap = selectors.size() > 1;

	const auto report = [&results, &related_slots, &emitted, has_related,
	                     selectors_can_overlap](const core::file_path id, const df::index_file_item& file,
	                                            const df::search_result& match)
	{
		if (selectors_can_overlap && !emitted.emplace(id).second)
		{
			return;
		}

		if (has_related)
		{
			related_slots.offer({df::related_axis_of(match.type), match.distance}, id, {file, match});
		}
		else
		{
			results.match_item(id, file, match);
		}
	};

	const auto report_folder =
		[&results, &emitted_folders, selectors_can_overlap](const core::folder_path path,
	                                                        const df::index_folder_item_ptr& folder)
	{
		if (selectors_can_overlap && !emitted_folders.emplace(path).second)
		{
			return;
		}

		results.match_folder(path, folder);
	};

	if (has_selector)
	{
		for (const auto& selector : selectors)
		{
			if (token.is_cancelled()) break;

			const auto recursive = selector.is_recursive();
			const auto& wildcard = selector.wildcard();

			files ff;
			std::vector<core::folder_path> folders = {selector.folder()};
			core::unique_folders folders_scanned;

			while (!folders.empty())
			{
				if (token.is_cancelled()) break;

				const auto current_folder = folders.back();
				folders.pop_back();

				// docs/design.md#navigation-and-search: a folder the search leaves out, with all under it, is not read.
				if (matcher.leaves_out_tree(current_folder.text())) continue;

				if (!folders_scanned.contains(current_folder))
				{
					folders_scanned.emplace(current_folder);

					const auto found_node = state.validate_folder(current_folder, refresh_from_file_system, now);

					if (found_node.folder)
					{
						// Keep the snapshot alive for the whole loop: folders_snapshot() returns a
						// temporary shared_ptr, and dereferencing it into the range-for only extends the
						// vector's lifetime through the initializer, not the loop body. A concurrent
						// replace_child() dropping the last other reference mid-loop would otherwise free
						// the vector out from under the iteration.
						const auto folders_snapshot = found_node.folder->folders_snapshot();

						for (const auto& folder_entry : *folders_snapshot)
						{
							if (token.is_cancelled()) break;

							const auto folder_path = current_folder.combine(folder_entry->name);

							if (folder_entry->is_excluded) continue;

							// The wildcard names the files being looked for, not the folders they are
							// under. Gating the descent on it left "*.jpg" searching only folders called
							// *.jpg, so every nested match was missed.
							if (recursive && folder_entry->can_recurse)
							{
								folders.emplace_back(folder_path);
							}

							if (selector.has_wildcard() && !wildcard_icmp(folder_entry->name, wildcard))
							{
								continue;
							}

							if ((!recursive && !matcher.has_terms) ||
							    matcher.match_folder(folder_path.text(), folder_path.name()).is_match())
							{
								report_folder(folder_path, folder_entry);
							}
						}

						if (matcher.need_metadata)
						{
							for (const auto& f : found_node.folder->files)
							{
								if (token.is_cancelled()) break;

								state.scan_item(found_node.folder, {current_folder, f.name}, false, false, false, false,
								                {}, false, f.ft);
							}
						}

						if (matcher.can_contain(found_node.folder->search_presence_summary))
						{
							for (const auto& file_node : found_node.folder->files)
							{
								if (token.is_cancelled()) break;

								const auto& file = file_node;

								if (!selector.has_wildcard() || wildcard_icmp(file_node.name, wildcard))
								{
									if (!(file.flags && df::index_item_flags::is_sidecar) || show_sidecars)
									{
										const auto id = current_folder.combine_file(file_node.name);
										const auto match = matcher.match_item(id, file);

										if (match.is_match())
										{
											report(id, file, match);
										}
									}
								}
							}
						}
					}
				}
			}
		}
	}
	else
	{
		index_folders_t listed;
		const auto& folders = context ? context->folders : (listed = index.all_folders());
		auto* const evaluator = context && context->evaluator && !has_related ? &*context->evaluator : nullptr;

		// Asks a folder's items one by one, as every folder was asked before there was a search index.
		// Folder masks are an early rejection only; each surviving item is checked against its own mask
		// and then by the authoritative exact matcher.
		const auto scan_folder = [&](const index_folders_t::value_type& folder_node)
		{
			if (!has_related && !matcher.can_match_folder &&
			    !matcher.can_contain(folder_node.second->search_presence_summary))
			{
				return;
			}

			if (matcher.leaves_out_tree(folder_node.first.text())) return;

			for (const auto& file_node : folder_node.second->files)
			{
				if (token.is_cancelled()) break;

				if (!(file_node.flags && df::index_item_flags::is_sidecar) || show_sidecars)
				{
					const auto path = folder_node.first.combine_file(file_node.name);
					const auto match = matcher.match_item(path, file_node);

					if (match.is_match())
					{
						report(path, file_node, match);
					}
				}
			}
		};

		if (evaluator)
		{
			// The search index answers below for every folder it read and has not seen change; only the
			// rest are asked item by item.
			for (const auto position : evaluator->view().unclean_folders())
			{
				if (token.is_cancelled()) break;

				const auto& folder_node = folders[position];
				if (!folder_node.second->is_in_collection) continue;

				core::bump(df::query_perf.index_scanned_folders);
				scan_folder(folder_node);
			}
		}

		// A count asks for items alone, so only results that list folders read every folder's name.
		if (!evaluator || T::lists_folders)
		{
			for (const auto& folder_node : folders)
			{
				if (token.is_cancelled()) break;
				if (!folder_node.second->is_in_collection) continue;

				if (!evaluator) scan_folder(folder_node);

				if constexpr (T::lists_folders)
				{
					if (matcher.match_folder(folder_node.first.text(), folder_node.first.name()).is_match())
					{
						results.match_folder(folder_node.first, folder_node.second);
					}
				}
			}
		}

		if (evaluator && matcher.has_terms && !token.is_cancelled())
		{
			core::bump(df::query_perf.index_answers);
			const auto docs = evaluator->evaluate(matcher, token);

			if (!token.is_cancelled())
			{
				const auto& snapshot = evaluator->index();
				docs.for_each([&results, &snapshot, &matcher](const uint32_t doc)
				{ results.match_doc(snapshot, doc, matcher); });
			}
		}
	}

	if (has_related && !token.is_cancelled())
	{
		related_slots.drain([&results](const core::file_path id, related_payload&& payload)
		{ results.match_item(id, payload.file, payload.match); });
	}
}

void index_state::query_items(const df::search_t& search,
                              const std::function<void(query_item_results, bool)>& found_callback,
                              const core::cancel_token& token, const search_execution execution)
{
	core::scope_locked_inc l(searching);

	_async.invalidate_view(view_invalid::view_layout);

	if (search.has_related())
	{
		record_feature_use(features::search_related);
	}

	if (search.is_duplicates())
	{
		record_feature_use(features::search_duplicates);
	}

	const auto& selectors = search.selectors();
	const auto has_selector = !selectors.empty();

	if (has_selector)
	{
		record_feature_use(features::search_folder);

		for (const auto& selector : selectors)
		{
			if (selector.is_recursive())
			{
				record_feature_use(features::search_flatten);
			}
		}
	}

	query_items_result results;
	{
		core::bump(df::query_perf.queries);
		core::perf_timer timer(df::query_perf.query_us, &df::query_perf.query_max_us);
		std::optional<search_context> context;
		if (!has_selector && !search.has_related()) context = make_search_context(execution);
		iterate_items(search, results, *this, token, _items, true, search.has_related(), context ? &*context : nullptr);
	}

	core::bump(df::query_perf.query_items, results.results.size());

	if (search.has_related())
	{
		const auto id = search.related().path;
		const auto folder = _items.find(id.folder());
		if (!(folder && folder->is_in_collection))
		{
			// The item the search started at is outside the collection, so the scan never saw it. It
			// still leads its own answer, which is what the negative distance orders it to.
			df::search_result anchor(df::search_result_type::similar);
			anchor.distance = -1;

			results.results.push_back({query_item_kind::existing, id, {}, {}, {}, anchor});
		}
	}

	if (search.has_term_type(df::search_term_type::text))
	{
		record_feature_use(features::search_text);
	}

	if (search.has_term_type(df::search_term_type::value))
	{
		record_feature_use(features::search_property);
	}

	if (search.has_term_type(df::search_term_type::has_type))
	{
		record_feature_use(features::search_type);
	}

	// The walk stops where the token was raised, so a cancelled pass has a partial set and must not
	// claim otherwise. Its caller re-opens and publishes the whole answer; a partial set announced
	// as complete settled the list showing fewer items than exist and said it was finished.
	found_callback(std::move(results.results), !token.is_cancelled());
}

df::item_set index_state::materialize_query_items(query_item_results items, const df::unique_items& existing) const
{
	core::assert_true(platform::is_ui_thread());
	core::bump(df::query_perf.materializations);
	core::bump(df::query_perf.materialize_items, items.size());
	core::perf_timer timer(df::query_perf.materialize_us, &df::query_perf.materialize_max_us);
	df::item_set results;
	results.reserve(items.size());

	for (auto& result : items)
	{
		df::item_element_ptr item;
		if (result.kind == query_item_kind::file)
		{
			item = existing.find(result.path);
			if (item)
			{
				item->update(result.path, result.file);
			}
			else
			{
				item = std::make_shared<df::item_element>(result.path, result.file);
			}
			item->search(result.match);
		}
		else if (result.kind == query_item_kind::folder)
		{
			item = existing.find(result.folder_path);
			if (!item)
			{
				item = std::make_shared<df::item_element>(result.folder_path, std::move(result.folder));
			}
		}
		else
		{
			item = existing.find(result.path);
			if (item) item->search(result.match);
		}

		if (item) results.add(item);
	}

	return results;
}

df::file_group_histogram index_state::count_matches(const df::search_t& search, const core::cancel_token& token,
                                                    const search_execution execution)
{
	count_items_result result;

	if (is_collection_search(search))
	{
		core::measure_ms ms(stats.count_matches_ms);
		core::bump(df::query_perf.counts);
		core::perf_timer timer(df::query_perf.count_us);
		std::optional<search_context> context;
		if (!search.has_selector() && !search.has_related()) context = make_search_context(execution);
		iterate_items(search, result, *this, token, _items, false, search.has_related(), context ? &*context : nullptr);
	}

	return result.summary;
}

std::vector<int> index_state::years_of_matches(const df::search_t& search, const core::cancel_token& token)
{
	years_of_items_result result;

	if (is_collection_search(search))
	{
		std::optional<search_context> context;
		if (!search.has_selector() && !search.has_related()) context = make_search_context(search_execution::automatic);
		iterate_items(search, result, *this, token, _items, false, search.has_related(), context ? &*context : nullptr);
	}

	// A walk cut short has seen only some of the years, and a count of some is not one to show.
	if (token.is_cancelled()) return {};
	return {result.years.begin(), result.years.end()};
}

core::unique_paths index_state::paths_of_matches(const df::search_t& search, const core::cancel_token& token)
{
	paths_of_items_result result;

	if (is_collection_search(search))
	{
		std::optional<search_context> context;
		if (!search.has_selector() && !search.has_related()) context = make_search_context(search_execution::automatic);
		iterate_items(search, result, *this, token, _items, false, search.has_related(), context ? &*context : nullptr);
	}

	return std::move(result.paths);
}

// docs/design.md#explore: what the person's searches list is what their years count, so each count is what clicking it
// lists. Their companions are the others held in their items as those searches hold a person: a name a file gives -
// its former names read as the face book keeps it, and not where a correction contradicts it - or a face confirmed as
// them. A year's face is the clearest face search found of them, a photo's before a video's, or else the largest
// region a file of theirs places them in.
void index_state::scope_explore_request(df::explore_request& request, const core::cancel_token& token)
{
	const auto& person = request.person;
	if (person.empty()) return;

	const auto theirs = paths_of_matches(df::explore_person_search(person), token);
	const auto listed = paths_of_matches(df::explore_person_search(person, true), token);
	if (token.is_cancelled()) return;

	core::hash_map<core::file_path, uint32_t, core::ihash, core::ieq> their_days;

	for (auto& sample : request.samples)
	{
		sample.scope = theirs.contains(sample.path)   ? df::explore_scope::theirs
		               : listed.contains(sample.path) ? df::explore_scope::suggested
		                                              : df::explore_scope::other;
		if (sample.scope == df::explore_scope::theirs && sample.day != 0) their_days.emplace(sample.path, sample.day);
	}

	const auto overview = faces::active_overview();
	const auto store = overview ? overview->store : nullptr;
	const auto roster = faces().book().people();
	const auto canonical = [&roster, &overview](const std::string_view name) -> std::string_view
	{
		if (roster) return roster->canonical_name(name);
		return overview && overview->roster ? overview->roster->canonical_name(name) : name;
	};

	const auto* const found = overview ? overview->find_person(person) : nullptr;
	if (found) request.suggested_faces = static_cast<uint32_t>(found->suggested.size());

	struct chosen_face
	{
		df::explore_face face;
		double rank = -1.0;
	};

	std::map<int, chosen_face> faces_by_year;

	if (found && store)
	{
		// Best match first, so of two as clear the better match stands for the year.
		for (const auto& member : found->confirmed)
		{
			if (member.face >= store->face_count()) continue;

			const auto& entry = store->entry(member.face);
			const auto& run = store->run(entry.run);
			const auto day = their_days.find(run.path);
			if (day == their_days.end()) continue;

			const auto year = df::explore_date(day->second).year;
			const auto rank = (entry.is_good() ? 2.0 : 0.0) + (run.video ? 0.0 : 1.0);
			auto& chosen = faces_by_year[year];
			if (rank <= chosen.rank) continue;

			chosen.rank = rank;
			chosen.face = {year, run.path, entry.bounds(), {}};
			if (run.video) chosen.face.frame_ms = entry.time_ms;
		}
	}

	std::vector<std::pair<uint32_t, std::vector<std::string>>> held;
	held.reserve(their_days.size());
	std::map<int, chosen_face> regions_by_year;

	// In the collection's order, so where two spellings name one companion the same one is shown each time. An item
	// with no date is still one they share, as their search lists it.
	for (const auto& sample : request.samples)
	{
		if (sample.scope != df::explore_scope::theirs) continue;
		if (token.is_cancelled()) return;

		const auto& path = sample.path;
		const auto file = find_item(path);
		const auto md = file.metadata.load();
		std::vector<std::string> names;

		const auto add = [&names](const std::string_view name)
		{
			const auto same = [name](const std::string& n) { return core::icmp(n, name) == 0; };
			if (!name.empty() && std::ranges::none_of(names, same)) names.emplace_back(name);
		};

		if (md && !prop::is_null(md->people))
		{
			core::split2(md->people, true, [&](const std::string_view part)
			{
				const auto raw = core::trim(part);
				if (!raw.empty() && !(overview && overview->file_name_contradicted(path, raw))) add(canonical(raw));
			});
		}

		if (overview)
		{
			if (const auto people = overview->picture_people.find(path); people != overview->picture_people.end())
			{
				for (const auto& p : people->second)
				{
					if (p.confirmed && p.person < overview->people.size()) add(overview->people[p.person].name);
				}
			}
		}

		held.emplace_back(sample.day, std::move(names));

		if (!md || sample.day == 0) continue;
		const auto year = df::explore_date(sample.day).year;
		if (faces_by_year.contains(year)) continue;

		for (const auto& region : faces::unpack_regions(md->face_regions, md->dimensions(), md->orientation))
		{
			if (!region.has_area() || core::icmp(canonical(region.name), person) != 0) continue;
			if (overview && overview->file_name_contradicted(path, region.name)) continue;

			// The largest, as the person is shown by the face they are clearest in; of two as large, by path, so the
			// choice is the same whichever is read first.
			const auto size = region.area.Width * region.area.Height;
			auto& chosen = regions_by_year[year];
			if (size < chosen.rank || (size == chosen.rank && !(path < chosen.face.path))) continue;

			chosen.rank = size;
			chosen.face = {year, path, region.area, {}};
		}
	}

	request.companions = df::explore_companions(held, person);
	for (auto& [year, chosen] : faces_by_year) request.faces.push_back(std::move(chosen.face));
	for (auto& [year, chosen] : regions_by_year) request.faces.push_back(std::move(chosen.face));
}

index_state::search_context index_state::make_search_context(const search_execution execution) const
{
	search_context result;
	result.folders = _items.all_folders();

	if (execution == search_execution::automatic)
	{
		if (auto snapshot = search_index(); snapshot && snapshot->location_version() == _locations.search_names_version())
		{
			result.evaluator.emplace(std::move(snapshot), result.folders);
			if (!result.evaluator->is_useful()) result.evaluator.reset();
		}
	}

	return result;
}

bool index_state::matches_collection_search(const df::search_matcher& matcher, const core::file_path path) const
{
	const auto folder = _items.find(path.folder());
	if (!folder || !folder->is_in_collection) return false;
	if (!matcher.can_match_folder && !matcher.can_contain(folder->search_presence_summary)) return false;

	const auto found = std::lower_bound(folder->files.begin(), folder->files.end(), path.name());
	if (found == folder->files.end() || icmp(found->name, path.name()) != 0) return false;
	if (found->flags && df::index_item_flags::is_sidecar) return false;

	return matcher.match_item(path, *found).is_match();
}

// Up to this many changed items, scanning them on top of the search index costs a query less than
// reading the collection again costs.
static uint64_t search_index_stale_tolerance(const uint64_t docs)
{
	return 1024 + docs / 32;
}

// Far beyond what any real collection needs, so it only stops a pathological one from holding memory
// that scanning does without.
constexpr size_t max_search_index_bytes = size_t{1} << 30;
// The least a document costs, so a collection certain to pass the ceiling is not read to find out.
constexpr size_t min_search_index_bytes_per_doc = 48;
// A burst of index changes settles before the collection is read again.
constexpr uint32_t search_index_debounce_ms = 1000;
// A prediction's count scans this many changed items at most on top of the search index.
constexpr uint64_t max_predicted_stale_docs = 20000;
// A pass counting hundreds of searches - a sidebar's rows - scans this many changed items at most per
// search; past it the pass counts as it did without the index.
constexpr uint64_t max_counted_stale_docs = 4096;

void index_state::publish_search_index(std::shared_ptr<const df::search_index> index)
{
	std::shared_ptr<const df::search_index> previous;
	const auto publishing = index != nullptr;

	{
		core::exclusive_lock lock(_summary_rw);
		previous = std::move(_summary._search_index);
		_summary._search_index = std::move(index);
	}

	// The sidebar may have counted without this snapshot - from summaries before any was read, or by
	// scanning while the last was too stale to use - so it counts again from this one. Only counts: a
	// snapshot changes no row.
	if (publishing) _async.invalidate_view(view_invalid::sidebar_counts);

	// The snapshot replaced here, with the folder nodes and metadata it held, is released after the lock.
}

void index_state::update_search_index()
{
	if (platform::is_closing() || !is_init_complete()) return;

	// Indexing rewrites folders faster than a snapshot could follow and needs the CPU a build would take.
	// Searches scan meanwhile, as they always did, and the pass that ends indexing asks again.
	const auto indexing_active = [this]
	{
		return platform::is_closing() || indexing.load() > 0 || scanning_items.load() > 0;
	};

	const auto folders = _items.all_folders();

	if (const auto current = search_index())
	{
		const df::search_index_view view(*current, folders);
		// Date terms are answered from the snapshot only on the day it was read, so the first pass of a new
		// day reads the collection again.
		const auto formats_current = current->location_version() == _locations.search_names_version() &&
		                             current->format_signature() == df::search_index::current_format_signature() &&
		                             current->date_day() == core::utc_now().to_days();

		// A small collection's tolerance can pass the point where no search would use the snapshot, so one
		// no search would use is read again however few items changed.
		if (formats_current && view.is_useful() &&
		    view.stale_doc_count(*current) <= search_index_stale_tolerance(view.collection_doc_count()))
		{
			return;
		}

		if (indexing_active())
		{
			// Past use to any search, while still holding the nodes and metadata indexing has replaced.
			if (!view.is_useful()) publish_search_index(nullptr);
			return;
		}
	}
	else if (indexing_active())
	{
		return;
	}

	size_t docs = 0;

	for (const auto& folder : folders)
	{
		if (folder.second && folder.second->is_in_collection) docs += folder.second->files.size();
	}

	if (docs * min_search_index_bytes_per_doc > max_search_index_bytes)
	{
		publish_search_index(nullptr);
		return;
	}

	const auto start_us = core::now_us();
	auto built = df::search_index::build(folders, _locations, ++_search_index_generation, indexing_active);
	if (!built) return;

	if (built->byte_size() > max_search_index_bytes)
	{
		publish_search_index(nullptr);
		return;
	}

	const auto elapsed_us = static_cast<uint64_t>(core::now_us() - start_us);
	stats.search_index_docs = static_cast<int>(built->doc_count());
	stats.search_index_bytes = built->byte_size();
	stats.search_index_build_ms = static_cast<int>(elapsed_us / 1000);
	core::bump(df::index_perf.search_index_builds);
	core::bump(df::index_perf.search_index_build_us, elapsed_us);
	core::record_peak(df::index_perf.search_index_build_max_us,
	                  static_cast<uint32_t>(std::min<uint64_t>(elapsed_us, UINT32_MAX)));
	df::index_perf.search_index_docs.store(built->doc_count(), std::memory_order_relaxed);
	df::index_perf.search_index_bytes.store(built->byte_size(), std::memory_order_relaxed);

	core::trace(std::format("Search index read {} items in {} ms, {}", built->doc_count(), elapsed_us / 1000,
	                        platform::format_size(core::file_size(static_cast<uint64_t>(built->byte_size())))));

	publish_search_index(std::move(built));
}

void index_state::queue_update_search_index()
{
	_async.queue_async_after(async_queue::index_search_single, search_index_debounce_ms, [this]
	{
		if (platform::is_closing()) return;
		update_search_index();
	});
}

index_state::search_context& search_counter::context()
{
	if (!_context) _context = _index.make_search_context();
	return *_context;
}

bool search_counter::is_indexed()
{
	const auto& ctx = context();
	return ctx.evaluator && ctx.evaluator->view().stale_doc_count(ctx.evaluator->index()) <= max_counted_stale_docs;
}

df::file_group_histogram search_counter::count(const df::search_t& search, const core::cancel_token& token)
{
	if (search.has_selector() || search.has_related()) return _index.count_matches(search, token);

	count_items_result result;
	core::bump(df::query_perf.counts);
	core::perf_timer timer(df::query_perf.count_us);
	iterate_items(search, result, _index, token, _index._items, false, false, &context());
	return result.summary;
}

std::optional<uint64_t> search_counter::try_count_items(const df::search_t& search, const core::cancel_token& token)
{
	if (search.is_empty() || search.has_related()) return std::nullopt;

	if (search.has_selector())
	{
		// One folder the index holds is read without asking the file system; a tree may be the whole
		// collection, and a folder it does not hold would be enumerated. A term needing metadata would
		// have each item of the folder not yet read opened and read here, keystroke after keystroke.
		const auto& selectors = search.selectors();
		if (selectors.size() != 1 || selectors.front().is_recursive() || !_index.is_collection_search(search))
			return std::nullopt;
		if (search.needs_metadata() || !_index._items.find(selectors.front().folder())) return std::nullopt;

		tally_items_result result;
		iterate_items(search, result, _index, token, _index._items, false, false, nullptr);
		if (token.is_cancelled()) return std::nullopt;
		return result.summary.total_items().count;
	}

	auto& ctx = context();
	if (!ctx.evaluator) return std::nullopt;

	// Every changed folder is scanned on top of the index, so only a nearly current one answers here.
	if (ctx.evaluator->view().stale_doc_count(ctx.evaluator->index()) > max_predicted_stale_docs) return std::nullopt;

	tally_items_result result;
	iterate_items(search, result, _index, token, _index._items, false, false, &ctx);
	if (token.is_cancelled()) return std::nullopt;
	return result.summary.total_items().count;
}

std::optional<uint32_t> search_counter::try_count_years(const df::search_t& search, const core::cancel_token& token)
{
	if (search.is_empty() || search.has_related() || search.has_selector()) return std::nullopt;

	auto& ctx = context();
	if (!ctx.evaluator) return std::nullopt;

	// As try_count_items: only a nearly current index answers, so the folders scanned on top of it are few.
	if (ctx.evaluator->view().stale_doc_count(ctx.evaluator->index()) > max_predicted_stale_docs) return std::nullopt;

	years_of_items_result result;
	iterate_items(search, result, _index, token, _index._items, false, false, &ctx);
	if (token.is_cancelled()) return std::nullopt;
	return static_cast<uint32_t>(result.years.size());
}

std::vector<index_state::auto_complete_word> search_counter::refinements(const df::search_t& search,
                                                                        const std::string_view prefix,
                                                                        const core::cancel_token& token)
{
	if (!search.has_terms() || search.has_related() || search.has_selector() || token.is_cancelled()) return {};
	// Appending a term to an OR need not narrow the whole expression.
	if (std::ranges::any_of(search.terms(), [](const auto& t)
	{
		// Do not resolve locations, compare face hashes or probe volumes to populate a dropdown.
		return t.modifiers.logical_op == df::search_term_modifier_bool::m_or ||
		       t.type == df::search_term_type::volume || t.type == df::search_term_type::face ||
		       t.type == df::search_term_type::location || t.type == df::search_term_type::area ||
		       t.type == df::search_term_type::remote;
	})) return {};
	auto& ctx = context();
	if (!ctx.evaluator) return {};
	const auto& index = ctx.evaluator->index();
	df::search_matcher matcher(search, core::utc_now().to_days(), &_index.locations(), _index.faces().book().people());
	resolve_copy_groups(matcher, search, _index._items);
	core::hash_map<std::string, int, core::ihash, core::ieq> counts;
	const auto record = [&](const uint32_t doc)
	{
		if (token.is_cancelled()) return;
		const auto add = [&](const df::search_term& t)
		{
			if (std::ranges::any_of(search.terms(), [&](const auto& existing)
			{
				if (existing.type != t.type) return false;
				if (t.type == df::search_term_type::media_type) return true;
				return existing.key == t.key && (t.key != prop::tag || core::icmp(existing.text, t.text) == 0);
			})) return;

			auto text = df::format_term(t);
			if (const auto sep = text.find(": "); t.type == df::search_term_type::value && t.key != prop::tag &&
			    sep != std::string::npos) text.erase(sep + 1, 1);
			if (prefix.empty() || core::starts(text, prefix) || (!t.text.empty() && core::starts(t.text, prefix)))
				++counts[text];
		};
		const df::search_term_modifier positive(true);
		add(df::search_term(index.file(doc).ft->group, positive));
		if (const auto* md = index.metadata(doc))
		{
			const auto value = [&](const prop::key_ref key, const core::cached v)
			{
				if (!v.is_empty()) add(df::search_term(key, v.sv(), positive));
			};
			value(prop::camera_model, md->camera_model);
			value(prop::lens, md->lens);
			value(prop::album, md->album);
			value(prop::label, md->label);
			if (!prop::is_null(md->rating)) add(df::search_term(prop::rating, static_cast<int>(md->rating), positive));
			unsigned tags = 0;
			core::split2(md->tags, true, [&](const std::string_view tag)
			{
				if (tags++ < 8) add(df::search_term(prop::tag, core::trim(tag), positive));
			});
		}
	};

	constexpr uint32_t sample = 64;
	constexpr uint32_t max_probes = 1024;
	if (index.doc_count() <= max_probes || std::ranges::all_of(search.terms(), [&](const auto& t)
	{ return index.is_indexed_term(t, false, false); }))
	{
		const auto matches = ctx.evaluator->evaluate(matcher, token);
		if (!token.is_cancelled()) matches.for_each(record, sample);
	}
	else
	{
		// On a large collection, a term without postings must not trigger a full scan per keystroke.
		// Probe across the snapshot instead; missing a refinement is preferable to holding up typing.
		unsigned matched = 0;
		for (uint64_t i = 0; i < max_probes && matched < sample && !token.is_cancelled(); ++i)
		{
			const auto doc = static_cast<uint32_t>(i * index.doc_count() / max_probes);
			const auto folder = index.doc_folder(doc);
			if (ctx.evaluator->view().is_clean_entry(folder) && index.listed_docs().test(doc) &&
			    matcher.match_all_terms(index.folders()[folder].path.text(), index.file(doc), index.metadata(doc))
			        .is_match())
			{
				record(doc);
				++matched;
			}
		}
	}

	std::vector<index_state::auto_complete_word> result;
	for (const auto& [text, n] : counts) result.emplace_back(text, std::vector<core::part_t>{}, n);
	std::ranges::sort(result, [](const auto& l, const auto& r)
	{ return l.occurrences == r.occurrences ? core::icmp(l.text, r.text) < 0 : l.occurrences > r.occurrences; });
	if (result.size() > 12) result.resize(12);
	return result;
}

search_kept_items search_counter::make_kept_items(const std::vector<core::file_path>& paths)
{
	search_kept_items result;

	auto& ctx = context();
	const auto* const evaluator = ctx.evaluator ? &*ctx.evaluator : nullptr;
	if (evaluator) result.docs = df::doc_set(evaluator->index().doc_count());

	// A view lists a folder's items together more often than not, so a folder is looked up once a run.
	core::folder_path last_folder;
	std::optional<uint32_t> last_entry;

	for (const auto& path : paths)
	{
		if (evaluator)
		{
			const auto& snapshot = evaluator->index();

			if (path.folder() != last_folder || last_folder.is_empty())
			{
				last_folder = path.folder();
				last_entry = snapshot.find_folder(last_folder);
				if (last_entry && !evaluator->view().is_clean_entry(*last_entry)) last_entry.reset();
			}

			if (last_entry)
			{
				if (const auto doc = snapshot.find_doc(*last_entry, path.name()))
				{
					result.docs.set(*doc);
					continue;
				}
			}
		}

		result.loose.emplace_back(path);
	}

	return result;
}

std::optional<uint64_t> search_counter::count_kept(const df::search_t& search, const search_kept_items& items,
                                                   const core::cancel_token& token)
{
	auto& ctx = context();
	if (search.has_selector() || search.has_related() || !ctx.evaluator) return std::nullopt;

	df::search_matcher matcher(search, core::utc_now().to_days(), &_index.locations(), _index.faces().book().people());
	resolve_copy_groups(matcher, search, _index._items);
	const auto docs = ctx.evaluator->evaluate(matcher, token);

	// Documents prepared against another snapshot number other items.
	if (items.docs.size() != docs.size()) return std::nullopt;

	auto result = docs.count_and(items.docs);

	for (const auto& path : items.loose)
	{
		if (token.is_cancelled()) break;
		if (_index.matches_collection_search(matcher, path)) ++result;
	}

	return result;
}

/////////////////////////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////////////////////////

index_state::index_state(async_strategy& as, const location_cache& locations) :
	_async(as), _locations(locations), _faces(std::make_unique<faces::face_search>(*this, as))
{
}

index_state::~index_state() = default;

void index_state::visit_collection_pictures(
	const bool photos, const bool videos,
	const std::function<void(core::file_path, const df::index_file_item&, bool video)>& visit) const
{
	for (const auto& [folder, node] : _items.all_folders())
	{
		if (platform::is_closing()) return;
		if (!node->is_in_collection.load()) continue;

		for (const auto& file : node->files)
		{
			if (!file.ft) continue;
			const auto video = file.ft->group == &file_group::video;
			if (video ? !videos : (!photos || !file.ft->has_trait(file_traits::bitmap))) continue;
			if (file.flags && (df::index_item_flags::is_sidecar | df::index_item_flags::is_offline)) continue;
			if (file.metadata_scanned.load() == core::date_t{} || needs_scan_impl(node, file, false, false)) continue;
			// The video group holds sound alone too: a file the index found no picture in has no face to find.
			if (video)
			{
				const auto md = file.metadata.load();
				if (!md || md->width <= 0 || md->height <= 0) continue;
			}
			visit(core::file_path(folder, file.name), file, video);
		}
	}
}

void index_state::save_face_record(const core::file_path path, std::vector<uint8_t> record, const uint64_t session)
{
	item_db_write write;
	write.path = path;
	write.faces = std::move(record);
	write.faces_session = session;
	enqueue_db_write(std::move(write));
}

void index_state::paths_moved(const std::span<const std::pair<core::file_path, core::file_path>> files)
{
	if (!files.empty()) _faces->book().moved(files);
}

void index_state::paths_moved(const std::span<const std::pair<core::folder_path, core::folder_path>> folders)
{
	if (!folders.empty()) _faces->book().moved(folders);
}

int index_state::face_threads()
{
	return thumbnail_decode_threads();
}

void index_state::enqueue_db_write(item_db_write write)
{
	if (_db_writes.push(std::move(write)))
	{
		// The database worker flushes writes after every task batch. One no-op task on the
		// empty-to-nonempty transition gives the write queue an explicit wake without flooding it.
		_async.queue_database([](database&) {});
	}
}

void index_state::enqueue_db_writes(std::vector<item_db_write> writes)
{
	if (writes.empty()) return;

	// The worker drains the write queue on every pass, so a producer that enqueues one row at a time
	// always finds it empty and wakes the database thread once per row - and each of those wakes opens
	// its own transaction. Handing over the whole group keeps it to one wake and one transaction.
	if (_db_writes.push_all(std::move(writes)))
	{
		_async.queue_database([](database&) {});
	}
}

void index_state::init_item_index()
{
	auto summary = std::make_shared<index_metadata_summary>();

	for (const auto& f : all_file_groups())
	{
		++summary->_distinct_words[core::cache(std::format("@{}", f->name))];
		++summary->_distinct_words[core::cache(std::format("@{}", f->plural_name))];
	}

	summary->_distinct_text[prop::genre] = core::dense_unique_strings{"Abstract"_c,
	                                                                  "Action & Adventure"_c,
	                                                                  "Action"_c,
	                                                                  "Aerial"_c,
	                                                                  "Alternative"_c,
	                                                                  "Analog"_c,
	                                                                  "Animation"_c,
	                                                                  "Anime"_c,
	                                                                  "Architectural"_c,
	                                                                  "Aviation"_c,
	                                                                  "Blues"_c,
	                                                                  "Brazilian"_c,
	                                                                  "Candid"_c,
	                                                                  "Children's"_c,
	                                                                  "Christian & Gospel"_c,
	                                                                  "Classic"_c,
	                                                                  "Classical"_c,
	                                                                  "Close-up"_c,
	                                                                  "Cloudscape"_c,
	                                                                  "Comedy"_c,
	                                                                  "Conceptual"_c,
	                                                                  "Concert Films"_c,
	                                                                  "Concert"_c,
	                                                                  "Conservation"_c,
	                                                                  "Country"_c,
	                                                                  "Dance"_c,
	                                                                  "Documentary"_c,
	                                                                  "Drama"_c,
	                                                                  "Easy Listening"_c,
	                                                                  "Electronic"_c,
	                                                                  "Family"_c,
	                                                                  "Fashion"_c,
	                                                                  "Film Noir"_c,
	                                                                  "Film still"_c,
	                                                                  "Fine-art"_c,
	                                                                  "Fire"_c,
	                                                                  "Fireworks"_c,
	                                                                  "Fitness & Workout"_c,
	                                                                  "Food"_c,
	                                                                  "Foreign"_c,
	                                                                  "Forensic"_c,
	                                                                  "Geophotography"_c,
	                                                                  "Glamour"_c,
	                                                                  "High key"_c,
	                                                                  "High-speed"_c,
	                                                                  "Hip-Hop/Rap"_c,
	                                                                  "Holiday"_c,
	                                                                  "Horror"_c,
	                                                                  "Independent"_c,
	                                                                  "Instrumental"_c,
	                                                                  "Jazz"_c,
	                                                                  "Kids & Family"_c,
	                                                                  "Kids"_c,
	                                                                  "Kirlian"_c,
	                                                                  "Landscape"_c,
	                                                                  "Latin"_c,
	                                                                  "Lifestyle"_c,
	                                                                  "Lo-fi"_c,
	                                                                  "Lomography"_c,
	                                                                  "Long-exposure"_c,
	                                                                  "Low key"_c,
	                                                                  "Macro"_c,
	                                                                  "Medical"_c,
	                                                                  "Monochrome"_c,
	                                                                  "Music Documentaries"_c,
	                                                                  "Music Feature Films"_c,
	                                                                  "Musicals"_c,
	                                                                  "Narrative"_c,
	                                                                  "New Age"_c,
	                                                                  "Night"_c,
	                                                                  "Nonfiction"_c,
	                                                                  "Opera"_c,
	                                                                  "Panorama"_c,
	                                                                  "Panoramic"_c,
	                                                                  "Photo op"_c,
	                                                                  "Photobiography"_c,
	                                                                  "Photojournalism"_c,
	                                                                  "Photowalking"_c,
	                                                                  "Podcast"_c,
	                                                                  "Polaroid"_c,
	                                                                  "Pop"_c,
	                                                                  "Portrait"_c,
	                                                                  "R&B"_c,
	                                                                  "Reality TV"_c,
	                                                                  "Reggae"_c,
	                                                                  "Rock"_c,
	                                                                  "Romance"_c,
	                                                                  "Satellite"_c,
	                                                                  "Sci-Fi & Fantasy"_c,
	                                                                  "Short Films"_c,
	                                                                  "Singer/Songwriter"_c,
	                                                                  "Social"_c,
	                                                                  "Soft focus"_c,
	                                                                  "Soul"_c,
	                                                                  "Soundtrack"_c,
	                                                                  "Special Interest"_c,
	                                                                  "Sports"_c,
	                                                                  "Star trail"_c,
	                                                                  "Still life"_c,
	                                                                  "Stock"_c,
	                                                                  "Street"_c,
	                                                                  "Subminiature"_c,
	                                                                  "Teens"_c,
	                                                                  "Thriller"_c,
	                                                                  "Time-lapse"_c,
	                                                                  "Travel"_c,
	                                                                  "Ultraviolet"_c,
	                                                                  "Underwater"_c,
	                                                                  "Urban"_c,
	                                                                  "Vernacular"_c,
	                                                                  "Vintage"_c,
	                                                                  "Vocal"_c,
	                                                                  "War"_c,
	                                                                  "Western"_c,
	                                                                  "World"_c};

	rebuild_sorted_words(*summary);

	index_metadata_summary_const_ptr published = std::move(summary);
	{
		core::exclusive_lock lock(_summary_rw);
		_summary._metadata.swap(published);
	}
}

void index_state::reset()
{
	_items.clear();
}

void index_state::add_distinct_other_folders(core::unique_folders folders)
{
	for (;;)
	{
		std::shared_ptr<const core::unique_folders> current;
		std::shared_ptr<const core::unique_folders> collection;
		{
			core::shared_lock lock(_summary_rw);
			current = _summary._distinct_other_folders;
			collection = _summary._distinct_folders;
		}

		// A collection folder is offered from _distinct_folders already. Adding each one here as a
		// re-walk found it unchanged copied this whole set once per folder.
		std::erase_if(folders, [&](const core::folder_path folder)
		{ return current->contains(folder) || collection->contains(folder); });

		if (folders.empty())
		{
			return;
		}

		// Build the immutable replacement outside the write lock, then publish only if current is unchanged.
		auto next = std::make_shared<core::unique_folders>(folders);
		next->insert(current->begin(), current->end());

		{
			std::shared_ptr<const core::unique_folders> published = next;
			core::exclusive_lock lock(_summary_rw);
			if (_summary._distinct_other_folders == current)
			{
				_summary._distinct_other_folders.swap(published);
				return;
			}
		}
	}
}

void index_state::invalidate_view(const view_invalid invalid) const
{
	_async.invalidate_view(invalid);
}

bool collection_takes_subfolders(const core::index_roots& roots, const core::unique_folders& without_subfolders,
                                 core::folder_path folder)
{
	for (;;)
	{
		if (core::is_excluded(roots, folder)) return false;
		if (roots.folders.contains(folder) && !without_subfolders.contains(folder)) return true;

		const auto parent = folder.parent();
		if (parent == folder) return false;
		folder = parent;
	}
}

bool collection_includes_folder(const core::index_roots& roots, const core::unique_folders& without_subfolders,
                                const core::folder_path folder)
{
	if (core::is_excluded(roots, folder)) return false;
	if (roots.folders.contains(folder)) return true;

	const auto parent = folder.parent();
	return parent != folder && collection_takes_subfolders(roots, without_subfolders, parent);
}

bool index_state::is_in_collection(const core::folder_path folder) const
{
	const auto parent = folder.parent();

	{
		core::shared_lock lock(_summary_rw);
		const auto& roots = _summary._roots;

		if (core::is_excluded(roots, folder))
		{
			return false;
		}

		// A root's subfolder is answered here only where the root takes its subfolders.
		if (roots.folders.contains(folder) ||
		    (roots.folders.contains(parent) && !_summary._roots_without_subfolders.contains(parent)))
		{
			return true;
		}
	}

	const auto found_folder = _items.find(folder);

	if (found_folder)
	{
		return found_folder->is_in_collection;
	}

	// Not indexed yet - created, copied in or renamed since the walk. It belongs with its nearest
	// indexed ancestor, unless an exclude or a root comes first on the way up. A root taken without its
	// subfolders holds it only where another root reaches through that one.
	for (auto ancestor = parent;; ancestor = ancestor.parent())
	{
		{
			core::shared_lock lock(_summary_rw);
			const auto& roots = _summary._roots;
			if (core::is_excluded(roots, ancestor)) return false;
			if (roots.folders.contains(ancestor))
				return collection_takes_subfolders(roots, _summary._roots_without_subfolders, ancestor);
		}

		const auto found_ancestor = _items.find(ancestor);
		if (found_ancestor) return found_ancestor->is_in_collection;
		if (ancestor.parent() == ancestor) return false;
	}
}

bool index_state::is_excluded_from_collection(const core::folder_path folder) const
{
	core::shared_lock lock(_summary_rw);
	return core::is_excluded(_summary._roots, folder);
}

bool index_state::member_takes_subfolders(const core::folder_path folder) const
{
	core::shared_lock lock(_summary_rw);
	const auto& without_subfolders = _summary._roots_without_subfolders;
	return !without_subfolders.contains(folder) ||
	       collection_takes_subfolders(_summary._roots, without_subfolders, folder);
}

static df::index_folder_item_ptr find_or_create_folder(index_items& items, const core::folder_path path,
                                                       const platform::folder_info& fd, const bool is_member)
{
	core::assert_true(!is_empty(fd.name));

	auto candidate = std::make_shared<df::index_folder_item>();
	candidate->name = fd.name;
	candidate->modified = fd.attributes.modified;
	candidate->created = fd.attributes.created;
	candidate->is_read_only = fd.attributes.is_readonly;
	candidate->can_recurse = fd.can_recurse;
	candidate->is_in_collection = is_member;
	const auto result = items.find_or_create(path, std::move(candidate));
	result->can_recurse = fd.can_recurse;
	return result;
}

// The folders a file's name is read with, and what its collection folder holds.
struct name_context
{
	core::cached folder;
	core::cached parent;
	prop::library_kind library = prop::library_kind::automatic;
};

void populate_file_info(df::index_file_item& file_node, const platform::file_info& fd, const bool cache_items_loaded,
                        const name_context& names)
{
	core::assert_true(!is_empty(fd.name));

	const auto name = fd.name;
	file_node.file_modified = core::date_t(fd.attributes.modified);
	file_node.file_created = fd.attributes.created;
	// Set or CLEAR these flags to reflect the current filesystem state. Clearing matters
	// for cloud-only placeholders: when OneDrive hydrates a file (offline -> online) the
	// is_offline flag must drop so the file is re-scanned via the normal (thumbnail) path.
	if (fd.attributes.is_readonly) file_node.flags |= df::index_item_flags::is_read_only;
	else file_node.flags &= ~df::index_item_flags::is_read_only;
	if (fd.attributes.is_offline) file_node.flags |= df::index_item_flags::is_offline;
	else file_node.flags &= ~df::index_item_flags::is_offline;
	file_node.size = fd.attributes.size;

	auto md = file_node.metadata.load();

	if (file_node.name != name)
	{
		file_node.name = name;
		file_node.ft = files::file_type_from_name(name);

		// A video the index has never scanned reads its name now, so its title shows before a slow scan of
		// a network folder reaches it. The scan that follows replaces this with the file's own tags.
		if (cache_items_loaded && md == nullptr && file_node.ft->has_trait(file_traits::video_metadata))
		{
			const auto ext_pos = core::find_ext(name);

			if (ext_pos != std::string_view::npos)
			{
				md = std::make_shared<prop::item_metadata>();
				derive_name_values(*md, name.substr(0, ext_pos), names.folder, names.parent, names.library);
				md->file_name = name;
				file_node.metadata.store(md);
			}
		}
	}

	if (md && md->file_name.sv() != name)
	{
		auto updated = std::make_shared<prop::item_metadata>(*md);
		updated->file_name = name;
		file_node.metadata.store(std::move(updated));
	}
}

index_state::validate_folder_result index_state::validate_folder(const folder_path folder_path,
                                                                 const bool refresh_from_file_system,
                                                                 const core::date_t timestamp)
{
	auto existing_snapshot = _items.find_snapshot(folder_path);
	auto existing_folder = existing_snapshot.folder;

	if (refresh_from_file_system || !existing_folder)
	{
		bool changes_detected = false;

		df::index_item_infos updated_files;
		df::index_folder_infos updated_folders;
		std::vector<core::folder_path> removed_folders;
		std::unordered_multimap<std::string_view, core::cached, core::ihash, core::ieq> sidecars;
		core::hash_set<std::string_view, core::ihash, core::ieq> sidecar_extensions;
		// Files whose stored checksum or picture hash no longer describes their bytes. Clearing the
		// node's copy only lasts the session: the rows keep theirs, and the next launch loads them.
		std::vector<core::file_path> stale_hashes;
		core::dense_unique_strings loaded_from_database;

		[[maybe_unused]] auto less_ptr_name = [](const auto& a, const auto& b)
		{
			return core::icmp(a->name, b->name) < 0;
		};
		auto less_name = [](const auto& a, const auto& b)
		{
			return core::icmp(a.name, b.name) < 0;
		};
		[[maybe_unused]] auto less_id = [](const auto& a, const auto& b)
		{
			return core::icmp(a.name, b.name) < 0;
		};

		auto contents = platform::iterate_file_items(folder_path, setting.show_hidden);

		if (!contents.success)
		{
			// Enumeration failed (offline volume, denied access, network drop). Rebuilding from
			// the empty listing would erase this branch of the index and expire its database rows.
			add_distinct_other_folders({folder_path});
			return {existing_folder, false, true};
		}

		std::ranges::sort(contents.folders, less_name);
		std::ranges::sort(contents.files, less_name);

		const name_context names{folder_path.name(), folder_path.parent().name(), library_kind_of(folder_path)};

		for (auto publication_attempt = 0; publication_attempt < 3; ++publication_attempt)
		{
			existing_snapshot = _items.find_snapshot(folder_path);
			existing_folder = existing_snapshot.folder;
			if (test_after_validate_folder_snapshot)
				test_after_validate_folder_snapshot(folder_path, publication_attempt);
			// A subfolder first seen here - created, copied in or renamed since the walk - belongs where this
			// folder does, unless an exclude names it or this folder is a root taken without its subfolders.
			// Only a walk demotes a folder.
			const auto is_member = existing_folder ? existing_folder->is_in_collection.load()
			                                       : is_in_collection(folder_path);
			const auto children_are_members = is_member && member_takes_subfolders(folder_path);
			const auto child_is_member = [this, children_are_members](const core::folder_path child)
			{
				return children_are_members && !is_excluded_from_collection(child);
			};
			changes_detected = false;
			updated_files.clear();
			updated_folders.clear();
			updated_folders.reserve(contents.folders.size());
			updated_files.reserve(contents.files.size());
			removed_folders.clear();
			sidecars.clear();
			sidecar_extensions.clear();
			stale_hashes.clear();
			loaded_from_database.clear();

			auto folder_first = contents.folders.begin();
			const auto folder_last = contents.folders.end();

			if (existing_folder)
			{
				const auto existing_folders = existing_folder->folders_snapshot();
				core::assert_true(std::ranges::is_sorted(contents.folders, less_name));
				core::assert_true(std::ranges::is_sorted(*existing_folders, less_ptr_name));

				if (contents.files.size() != existing_folder->files.size() ||
				    contents.folders.size() != existing_folders->size())
				{
					changes_detected = true;
				}

				auto old_first = existing_folders->begin();
				const auto old_last = existing_folders->end();

				while (folder_first != folder_last && old_first != old_last)
				{
					const auto d = icmp(folder_first->name, (*old_first)->name);

					if (d < 0)
					{
						// create: only in new
						const auto child = folder_path.combine(folder_first->name);
						updated_folders.emplace_back(
							find_or_create_folder(_items, child, *folder_first, child_is_member(child)));
						changes_detected = true;
						++folder_first;
					}
					else if (d > 0)
					{
						// remove: only in old
						removed_folders.emplace_back(folder_path.combine((*old_first)->name));
						changes_detected = true;
						++old_first;
					}
					else
					{
						// copy: in both
						const auto child = folder_path.combine(folder_first->name);
						auto index_folder_item = find_or_create_folder(_items, child, *folder_first,
						                                               child_is_member(child));
						updated_folders.emplace_back(index_folder_item);
						if (*old_first != index_folder_item) changes_detected = true;
						++folder_first;
						++old_first;
					}
				}

				// Folders left only in the old list. The merge above stops as soon as either side runs
				// out, so without this a folder deleted from the end - or the only folder there was -
				// was never recorded as removed, and everything indexed beneath it stayed searchable.
				while (old_first != old_last)
				{
					removed_folders.emplace_back(folder_path.combine((*old_first)->name));
					changes_detected = true;
					++old_first;
				}
			}
			else
			{
				changes_detected = true;
			}

			while (folder_first != folder_last)
			{
				// only in new
				const auto child = folder_path.combine(folder_first->name);
				updated_folders.emplace_back(
					find_or_create_folder(_items, child, *folder_first, child_is_member(child)));
				changes_detected = true;
				++folder_first;
			}

			auto file_first = contents.files.begin();
			const auto file_last = contents.files.end();

			const auto forget_hashes = [&stale_hashes, &folder_path](df::index_file_item& info)
			{
				// Asked of the copy, so a file cleared for two reasons is recorded once.
				if (info.crc32c.load() != 0 || info.phash.load() != nullptr)
				{
					stale_hashes.emplace_back(folder_path.combine_file(info.name));
				}

				info.crc32c = 0;
				info.phash = nullptr;
			};

			if (existing_folder)
			{
				auto old_first = existing_folder->files.begin();
				const auto old_last = existing_folder->files.end();

				while (file_first != file_last && old_first != old_last)
				{
					const auto d = icmp(file_first->name, old_first->name);

					if (d < 0)
					{
						// create: only in new
						df::index_file_item info;
						populate_file_info(info, *file_first, _cache_items_loaded, names);
						updated_files.emplace_back(info);
						changes_detected = true;
						++file_first;
					}
					else if (d > 0)
					{
						// remove: only in old
						changes_detected = true;
						++old_first;
					}
					else
					{
						if (old_first->file_modified != core::date_t(file_first->attributes.modified))
						{
							changes_detected = true;
						}

						// copy: in both
						df::index_file_item info = *old_first;
						const auto was_loaded_from_database = !old_first->file_modified.load().is_valid();
						info.metadata.store(old_first->metadata);
						info.metadata_scanned = old_first->metadata_scanned.load();
						info.crc32c = old_first->crc32c.load();
						info.phash = old_first->phash.load();

						// The bytes changed, so a hash of the previous bytes is no longer a description of
						// this file. Clearing it is what asks the displayed-item worker to compute it again;
						// carrying it forward would report an edited file and an untouched copy as identical.
						//
						// A node built from the database carries no filesystem stamp at all - db_item_t has
						// neither a modified time nor a size - so for those the question is answered by the
						// scan stamp instead, which is persisted and is the same test needs_scan_impl makes.
						// Reading the absent stamp as a difference wiped every cached checksum on the first
						// validation of every launch; reading it as a match would keep a stale one forever.
						const auto fs_modified = core::date_t(file_first->attributes.modified);
						const auto old_modified = old_first->file_modified.load();

						const auto content_changed = old_modified.is_valid()
						                                 ? (old_modified != fs_modified ||
						                                    old_first->size.to_int64() != file_first->attributes.size)
						                                 : (old_first->metadata_scanned.load() < fs_modified);

						if (content_changed)
						{
							changes_detected = true;
							// The picture hash describes the previous bytes just as the checksum does, and
							// it is persisted - so a hash left behind here reports an edited file and an
							// untouched copy as the same picture for every session that follows.
							forget_hashes(info);
						}

						const auto was_offline = old_first->flags && df::index_item_flags::is_offline;
						populate_file_info(info, *file_first, _cache_items_loaded, names);
						if (was_loaded_from_database) loaded_from_database.emplace(info.name);
						const auto now_offline = info.flags && df::index_item_flags::is_offline;

						if (was_offline != now_offline)
						{
							// The cloud (offline) status flipped. OneDrive hydration preserves the
							// file's modified time, so this is often the ONLY change -- it must mark the
							// folder dirty, otherwise the updated node (with the cleared is_offline flag)
							// is discarded and the file is never re-scanned online.
							changes_detected = true;
						}

						if (was_offline && !now_offline)
						{
							// A cloud-only placeholder was just hydrated (downloaded). Force a full
							// re-scan so it gets a real thumbnail, content hash and full metadata (tags,
							// camera, etc.) that the offline shell path could not provide.
							info.metadata_scanned = core::date_t{};
							forget_hashes(info);
						}

						updated_files.emplace_back(info);
						++file_first;
						++old_first;
					}
				}
			}

			while (file_first != file_last)
			{
				// only in new
				df::index_file_item info;
				populate_file_info(info, *file_first, _cache_items_loaded, names);
				updated_files.emplace_back(info);
				changes_detected = true;
				++file_first;
			}

			for (const auto& f : updated_files)
			{
				for (const auto& sc : f.ft->sidecars)
				{
					sidecar_extensions.emplace(sc);
				}
			}

			// The names of the files that keep sidecars. A subtitle named for one of them is that file's alone:
			// with Johnny.English.mkv beside Johnny.mkv, Johnny.English.srt is the first film's, not the
			// second's in English.
			core::hash_set<std::string_view, core::ihash, core::ieq> owner_stems;

			for (const auto& f : updated_files)
			{
				if (!f.ft->sidecars.empty())
				{
					const auto file_name = f.name.sv();
					owner_stems.emplace(file_name.substr(0, core::find_ext(file_name)));
				}
			}

			for (const auto& f : updated_files)
			{
				if (!(f.flags && df::index_item_flags::is_offline) && f.name[0] != '.')
				{
					const auto name = f.name;
					const auto extension_pos = core::find_ext(name);
					auto ext = name.substr(extension_pos);
					if (!ext.empty() && ext[0] == '.') ext = ext.substr(1);

					if (sidecar_extensions.contains(ext))
					{
						const auto path = folder_path.combine_file(name);
						const auto without_extension = path.file_name_without_extension();

						sidecars.emplace(without_extension, name);

						// Movie.en.srt, Movie.English.forced.srt: a subtitle names its language, and whether it is
						// forced, after the name of the video it belongs to.
						if (is_subtitle_extension(ext))
						{
							auto stem = without_extension;

							for (auto i = 0; i < 2 && !owner_stems.contains(stem); ++i)
							{
								const auto dot = stem.rfind('.');
								if (dot == std::string_view::npos || !is_subtitle_suffix(stem.substr(dot + 1))) break;
								stem = stem.substr(0, dot);
								sidecars.emplace(stem, name);
							}
						}

						if (core::icmp(ext, "xmp") == 0)
						{
							auto ps = f.metadata.load();

							if (f.metadata_scanned < f.file_modified)
							{
								auto updated = ps ? std::make_shared<prop::item_metadata>(*ps)
								                  : std::make_shared<prop::item_metadata>();
								metadata_xmp::parse(*updated, path);
								f.metadata.store(updated);
								ps = std::move(updated);
								f.metadata_scanned = timestamp;
								changes_detected = true;
							}

							const auto raw_file = ps ? ps->raw_file_name : core::cached{};

							if (!is_empty(raw_file))
							{
								sidecars.emplace(raw_file, name);
							}
						}
					}
				}
			}

			for (const auto& file : updated_files)
			{
				const auto name = file.name;
				const auto path = folder_path.combine_file(name);

				if (!file.ft->sidecars.empty())
				{
					const auto without_extension = path.file_name_without_extension();

					std::set<std::string_view> updated_sidecars;
					const auto found_with_extension = sidecars.equal_range(name);

					for (auto it = found_with_extension.first; it != found_with_extension.second; ++it)
					{
						updated_sidecars.emplace(it->second);
					}

					const auto found_without_extension = sidecars.equal_range(without_extension);

					for (auto it = found_without_extension.first; it != found_without_extension.second; ++it)
					{
						updated_sidecars.emplace(it->second);
					}

					const auto ps = file.metadata.load();
					const auto combined = core::combine(updated_sidecars);
					core::cached xmp;

					for (const auto& sc_name : updated_sidecars)
					{
						const auto ext = sc_name.substr(core::find_ext(sc_name));

						if (core::icmp(ext, ".xmp") == 0)
						{
							xmp = core::cache(sc_name);
						}

						const auto found = find_file(updated_files, sc_name);

						if (found != updated_files.end())
						{
							found->flags |= df::index_item_flags::is_sidecar;
						}
					}

					if ((ps && (icmp(ps->sidecars, combined) != 0 || icmp(ps->xmp, xmp) != 0)) ||
					    (!ps && (!combined.empty() || !is_empty(xmp))))
					{
						const auto was_loaded_from_database = loaded_from_database.contains(file.name);
						auto updated = ps ? std::make_shared<prop::item_metadata>(*ps)
						                  : std::make_shared<prop::item_metadata>();
						updated->sidecars = core::cache(combined);
						updated->xmp = xmp;
						file.metadata.store(std::move(updated));
						if (!was_loaded_from_database) file.metadata_scanned = core::date_t{};
						changes_detected = true;
					}
				}
			}

			for (const auto& f : updated_files)
			{
				f.calc_search_presence();
			}

			if (changes_detected)
			{
				core::assert_true(std::ranges::is_sorted(updated_files, less_id));
				core::assert_true(std::ranges::is_sorted(updated_folders, less_ptr_name));

				auto folder_node = std::make_shared<df::index_folder_item>(std::move(updated_files),
				                                                           std::move(updated_folders));

				if (existing_folder)
				{
					folder_node->name = existing_folder->name;
					folder_node->is_read_only = existing_folder->is_read_only;
					folder_node->is_excluded = existing_folder->is_excluded.load();
					folder_node->is_in_collection = existing_folder->is_in_collection.load();
					folder_node->volume = existing_folder->volume;
					folder_node->created = existing_folder->created;
					folder_node->modified = existing_folder->modified;
				}
				else
				{
					folder_node->name = folder_path.name();
					folder_node->is_in_collection = is_member;
				}

				core::assert_true(!is_empty(folder_node->name));
				folder_node->reset_search_presence();

				// The snapshot this node was built from was read before the enumeration, which holds no
				// lock. Another thread that rebuilt or scanned this folder since then has newer state in
				// the index, and it is in the node rather than in the file items - which were copied,
				// atomics and all, when this pass started. Publishing over it would lose every scan
				// result recorded in that window and send those files back through the scanner.
				auto published = _items.replace_if(folder_path, existing_folder, existing_snapshot.content_revision,
				                                   folder_node);

				// Except a node that holds nothing, which has nothing to lose. When this folder had no
				// node at all, the usual one is the placeholder a validation of the parent creates for it
				// while this pass enumerates - and losing to that answered an empty folder as its
				// contents. It is replaced, keeping what the parent learned about the folder itself.
				if (published != folder_node && published && !existing_folder && published->files.empty() &&
				    published->folders_snapshot()->empty())
				{
					folder_node->is_read_only = published->is_read_only;
					folder_node->is_excluded = published->is_excluded.load();
					folder_node->is_in_collection = published->is_in_collection.load();
					folder_node->volume = published->volume;
					folder_node->created = published->created;
					folder_node->modified = published->modified;
					const auto current_snapshot = _items.find_snapshot(folder_path);
					published = current_snapshot.folder == published
					                ? _items.replace_if(folder_path, published, current_snapshot.content_revision,
					                                    folder_node)
					                : current_snapshot.folder;
				}

				if (published != folder_node)
				{
					if (published == existing_folder && existing_folder)
					{
						if (publication_attempt + 1 < 3) continue;
						queue_deferred_validation(folder_path, false);
					}
					// Lost the race. Discarding this pass costs only work that will be redone; the
					// removals it found were decided against the same stale view, so they go too.
					add_distinct_other_folders({folder_path});
					return {published, false, false, published == existing_folder && existing_folder};
				}

				_items.erase(removed_folders);

				// The published node no longer holds the changed files' hashes; the rows are cleared to
				// match, or the next launch would load them back as a description of bytes that are gone.
				if (!stale_hashes.empty())
				{
					std::vector<item_db_write> writes;
					writes.reserve(stale_hashes.size());

					for (const auto& path : stale_hashes)
					{
						item_db_write write;
						write.path = path;
						write.clear_hashes = true;
						writes.emplace_back(std::move(write));
					}

					enqueue_db_writes(std::move(writes));
				}

				return {folder_node, changes_detected};
			}
			break;
		}
	}

	add_distinct_other_folders({folder_path});

	return {existing_folder, false};
}

bool needs_scan_impl(const df::index_folder_item_ptr& f, const df::index_file_item& file, const bool thumbnail_needed,
                     const bool scan_if_offline)
{
	// Offline (cloud-only) files are also eligible for scanning: scan_item routes them
	// through the Windows Shell property store, which reads cached metadata WITHOUT
	// hydrating (downloading) the file. scan_if_offline is retained for API stability.
	(void)scan_if_offline;

	// Media, and the other files whose metadata the index keeps: Commodore images, by their listing.
	if (file.ft->can_cache())
	{
		if (thumbnail_needed)
		{
			return true;
		}

		const auto xmp_file_name = file.xmp();

		if (!is_empty(xmp_file_name))
		{
			const auto& xmp_file = find_file(f->files, xmp_file_name);

			if (xmp_file != f->files.end())
			{
				// xmp metadata is scanned during validate folders
				// here return true if scan is newer then parent folder scan
				if (file.metadata_scanned < xmp_file->file_modified)
				{
					return true;
				}
			}
		}

		return file.metadata_scanned < file.file_modified;
	}

	return false;
}

void index_state::scan_uncached(const core::cancel_token& token)
{
	core::scope_locked_inc l(indexing);
	_fully_loaded = false;
	std::vector<core::file_path> uncached;
	auto seek_free = _faces->is_enabled();
	scan_storage_probe storage;

	size_t items_in_index = 0;

	{
		// create list of uncached
		const auto folders = _items.all_folders();

		for (const auto& folder : folders)
		{
			if (folder.second->is_in_collection)
			{
				const auto before = uncached.size();
				for (const auto& file : folder.second->files)
				{
					if (file.ft->can_cache())
					{
						items_in_index += 1;

						if (needs_scan_impl(folder.second, file, false, false))
						{
							uncached.emplace_back(folder.first, file.name);
						}
					}
					if (seek_free && uncached.size() != before) seek_free = storage.seek_free(folder.first);
				}
			}
		}
	}

	stats.index_item_count = static_cast<int>(items_in_index);
	stats.index_item_remaining = static_cast<int>(uncached.size());
	const auto publish_progress = [this, total = stats.index_item_count](const int remaining, const bool invalidate)
	{
		_indexing_progress.store(
			std::make_shared<const index_progress_snapshot>(index_progress_snapshot{total, remaining}));
		if (invalidate) _async.invalidate_view(view_invalid::view_layout);
	};

	publish_progress(stats.index_item_remaining, true);

	const auto permit = uncached.empty() ? faces::scan_io_gate::permit_ptr{} : _faces->scan_io().start_index(seek_free);
	if (!uncached.empty() && !permit) return;

	// A first index walks the whole collection here, so the database hand-off is grouped: one row at
	// a time woke the database thread and opened a transaction per file.
	db_write_batch writes(*this);
	auto scanned_since_progress = 0;

	for (const auto& id : uncached)
	{
		if (token.is_cancelled()) break;

		const auto f = _items.find(id.folder());

		if (f)
		{
			scan_item(f, id, false, false, false, false, {}, false, files::file_type_from_name(id.name()), false, true,
			          true, &writes);
		}

		--stats.index_item_remaining;
		if (++scanned_since_progress >= 64)
		{
			scanned_since_progress = 0;
			publish_progress(stats.index_item_remaining, true);
		}
	}

	writes.flush();
	stats.index_item_remaining = 0;
	publish_progress(0, false);

	_async.invalidate_view(view_invalid::view_layout | view_invalid::group_layout);
	_fully_loaded = !token.is_cancelled() && _collection_discovery_complete;
}

std::vector<folder_scan_item> index_state::scan_items(const core::index_roots& roots, const bool recursive,
                                                      const bool scan_if_offline, const core::cancel_token& token,
                                                      std::vector<core::folder_path>* const unlisted)
{
	const auto permit = _faces->scan_io().start_index();
	if (!permit) return {};
	const auto now = core::utc_now();

	std::vector<folder_scan_item> results;
	std::vector<core::folder_path> folders_to_scan = {roots.folders.begin(), roots.folders.end()};

	auto update_index_summary = false;
	db_write_batch writes(*this);
	core::unique_folders revisited;

	while (!folders_to_scan.empty())
	{
		if (token.is_cancelled()) break;

		const auto folder_path = folders_to_scan.back();
		folders_to_scan.pop_back();

		if (!is_excluded(roots, folder_path))
		{
			const auto node = validate_folder(folder_path, true, now);

			// The node may predate the file system, so it is listed once the rest of the walk is done,
			// by when the writers holding it up have usually moved on. A second deferral lists it as it
			// stands rather than leave it out.
			if (node.deferred && revisited.emplace(folder_path).second)
			{
				folders_to_scan.insert(folders_to_scan.begin(), folder_path);
				continue;
			}

			if (node.enumeration_failed && unlisted) unlisted->emplace_back(folder_path);

			// Null when enumeration failed for a folder that was never indexed - an offline volume,
			// a dropped share, or a directory that grants write but not list.
			if (!node.folder) continue;

			for (const auto& file : node.folder->files)
			{
				if (token.is_cancelled()) break;
				scan_item(node.folder, folder_path.combine_file(file.name), false, false, false, scan_if_offline, {},
				          false, file.ft, false, true, true, &writes);
				results.emplace_back(folder_path, file);
			}

			// Per folder, so a long walk neither holds the rows nor loses more than one folder's work.
			writes.flush();

			if (recursive)
			{
				// See the comment at the other folders_snapshot() call sites: the returned shared_ptr
				// must outlive the loop, not just the range-for initializer.
				const auto folders_snapshot = node.folder->folders_snapshot();

				for (const auto& sub_folder : *folders_snapshot)
				{
					if (sub_folder->can_recurse) folders_to_scan.emplace_back(folder_path.combine(sub_folder->name));
				}
			}

			update_index_summary = update_index_summary || (node.folder->is_in_collection && node.was_updated);
		}
	}

	for (const auto& file_path : roots.files)
	{
		const auto node = validate_folder(file_path.folder(), true, now);

		if (token.is_cancelled()) break;
		if (!node.folder) continue;
		const auto found_file = find_file(node.folder->files, file_path.name());

		if (found_file != node.folder->files.end())
		{
			scan_item(node.folder, file_path, false, false, false, scan_if_offline, {}, false, found_file->ft, false,
			          true, true, &writes);
			results.emplace_back(file_path.folder(), *found_file);
		}
	}

	if (update_index_summary)
	{
		_async.invalidate_view(view_invalid::index_summary);
	}

	return results;
}

// What the shell's property store says about a file, in the item's terms, with its cached thumbnail
// decoded.
static platform::get_cached_file_properties_response read_cached_file_properties(const core::file_path path,
                                                                                 prop::item_metadata& properties_out,
                                                                                 df::const_image_ptr& thumbnail_out)
{
	platform::shell_properties shell;
	const auto result = platform::read_shell_properties(path, shell);
	if (result != platform::get_cached_file_properties_response::ok) return result;

	if (shell.album_artist) properties_out.album_artist = core::cache(*shell.album_artist);
	if (shell.artist) properties_out.artist = core::cache(*shell.artist);
	if (shell.title) properties_out.title = core::cache(*shell.title);
	if (shell.genre) properties_out.genre = core::cache(*shell.genre);
	if (shell.album) properties_out.album = core::cache(*shell.album);
	if (shell.comment) properties_out.comment = core::cache(*shell.comment);
	if (shell.year) properties_out.year = static_cast<uint16_t>(*shell.year);
	if (shell.track) properties_out.track.x = static_cast<int16_t>(*shell.track);
	if (shell.width) properties_out.width = static_cast<uint16_t>(std::min<uint32_t>(*shell.width, 0xffff));
	if (shell.height) properties_out.height = static_cast<uint16_t>(std::min<uint32_t>(*shell.height, 0xffff));
	if (shell.orientation) properties_out.orientation = static_cast<core::orientation>(*shell.orientation);
	if (shell.date_taken)
		properties_out.dates.add_utc(prop::date_source::shell_date_taken, core::date_t(*shell.date_taken));

	// Joined into Diffractor's space-separated (quoted) tag form.
	if (!shell.keywords.empty() && is_empty(properties_out.tags))
	{
		properties_out.tags = core::cache(core::combine(shell.keywords));
	}

	if (shell.latitude && shell.longitude)
		properties_out.coordinate = gps_coordinate(*shell.latitude, *shell.longitude);
	if (!shell.thumbnail.empty()) thumbnail_out = load_image_file(shell.thumbnail);
	return result;
}

// The shell's thumbnail, made into an item thumbnail. Pixels that make no thumbnail are a fail.
static platform::get_cached_file_properties_response read_shell_thumbnail(const core::file_path path,
                                                                          const sizei requested_extent,
                                                                          const bool allow_network,
                                                                          df::const_image_ptr& thumbnail_out)
{
	platform::bgra_pixels pixels;
	const auto response = platform::get_shell_thumbnail(path, requested_extent, allow_network, pixels);
	if (response != platform::get_cached_file_properties_response::ok) return response;

	const auto surface = std::make_shared<core::surface>();
	const auto view = core::packed_view(reinterpret_cast<const uint32_t*>(pixels.pixels.data()),
	                                    static_cast<int>(pixels.width), static_cast<int>(pixels.height),
	                                    core::pixel_format::bgra8);
	if (!surface->assign(view)) return platform::get_cached_file_properties_response::fail;

	files ff;
	auto image = ff.surface_to_thumbnail(surface);
	if (!is_valid(image)) return platform::get_cached_file_properties_response::fail;

	thumbnail_out = std::move(image);
	return platform::get_cached_file_properties_response::ok;
}

void index_state::scan_offline_item(const df::index_folder_item_ptr& /*folder*/, const file_path file_path,
                                    const bool thumbnail_needed, const std::weak_ptr<df::item_element>& item,
                                    const bool publish_to_item, const df::index_file_item& file, const core::date_t now,
                                    const bool invalidate_summary, const uint64_t thumbnail_generation)
{
	// Cloud-only placeholder (OneDrive Files On-Demand, GVFS, etc.). Read cached metadata
	// (and, when the shell has one, a cached thumbnail) via the Windows Shell property
	// store WITHOUT hydrating (downloading) the file. Verified empirically that this does
	// not trigger a download for online-only files. We never compute a content hash
	// (crc32c) for these items, so they are excluded from hash-based duplicate matching.
	// Full hydration only happens when the user explicitly opens/accesses the file.
	const auto want_thumb = thumbnail_needed && publish_to_item;

	auto metadata = std::make_shared<prop::item_metadata>();
	df::const_image_ptr shell_thumbnail;
	const auto resp = read_cached_file_properties(file_path, *metadata, shell_thumbnail);

	// A cloud-only video's name is read as any other's is, or it would lose the show, episode and kind its name gave.
	const auto derive_names = [&]
	{
		if (file.ft && file.ft->has_trait(file_traits::video_metadata))
		{
			const auto folder_path = file_path.folder();
			derive_name_values(*metadata, file_path.file_name_without_extension(), folder_path.name(),
			                   folder_path.parent().name(), library_kind_of(folder_path));
		}
	};

	item_db_write write;
	write.path = file_path;
	write.metadata_scanned = now;
	auto in_collection = false;
	if (resp == platform::get_cached_file_properties_response::ok)
	{
		core::scope_locked_inc l(scanning_items);

		metadata->file_name = file_path.name();
		derive_names();

		df::const_image_ptr thumbnail_image;

		if (is_valid(shell_thumbnail))
		{
			files ff;

			thumbnail_image = shell_thumbnail;
			const auto max_extent = setting.thumbnail_max_dimension;
			const auto thumb_extent = thumbnail_image->dimensions();

			if (max_extent.cx < thumb_extent.cx || max_extent.cy < thumb_extent.cy)
			{
				const auto surf = ff.image_to_surface(thumbnail_image, max_extent, false, {}, decode_intent::thumbnail);
				thumbnail_image = ff.surface_to_thumbnail(surf);
			}

			if (is_valid(thumbnail_image) && thumbnail_image->data().size() < core::two_fifty_six_k)
			{
				write.thumb = thumbnail_image;
				write.thumb_scanned = file.file_modified;
			}
			else
			{
				thumbnail_image.reset();
			}
		}
		else if (want_thumb)
		{
			// Metadata came back but no cached thumbnail is available offline.
			publish_thumbnail_failure(item, file_path, thumbnail_generation);
		}

		const auto published = _items.update_file(file_path, [&](const df::index_folder_item_ptr& current_folder,
		                                                         const df::index_file_item& current_file)
		{
			write.modified = current_file.file_modified;
			const auto existing_metadata = current_file.metadata.load();

			if (existing_metadata)
			{
				metadata->sidecars = existing_metadata->sidecars;
				metadata->xmp = existing_metadata->xmp;
				metadata->media_position = existing_metadata->media_position;
			}

			current_file.metadata_scanned = now;
			current_file.metadata.store(metadata);
			write.md = metadata;
			current_file.calc_search_presence();
			current_folder->update_search_presence(current_file);
			in_collection = current_folder->is_in_collection.load();
			return true;
		});

		if (!published) return;

		if (publish_to_item && is_valid(thumbnail_image))
		{
			publish_thumbnail(item, file_path, thumbnail_image, {}, write.modified.value_or(core::date_t{}),
			                  thumbnail_generation, false, true);
		}
	}
	else
	{
		// Shell had no cached data. Still persist a properties row (with metadata_scanned)
		// so we do not re-scan this file on every startup. We write the (empty) metadata via
		// write.md so perform_writes performs an insert-or-replace that creates the row -- a
		// bare metadata_scanned update would affect zero rows when no row exists yet.
		metadata->file_name = file_path.name();
		derive_names();
		const auto published = _items.update_file(file_path, [&](const df::index_folder_item_ptr& current_folder,
		                                                         const df::index_file_item& current_file)
		{
			write.modified = current_file.file_modified;
			const auto existing_metadata = current_file.metadata.load();
			if (existing_metadata)
			{
				metadata->sidecars = existing_metadata->sidecars;
				metadata->xmp = existing_metadata->xmp;
				metadata->media_position = existing_metadata->media_position;
			}
			current_file.metadata_scanned = now;
			current_file.metadata.store(metadata);
			write.md = metadata;
			current_file.calc_search_presence();
			current_folder->update_search_presence(current_file);
			in_collection = current_folder->is_in_collection.load();
			return true;
		});

		if (!published) return;

		if (want_thumb)
		{
			publish_thumbnail_failure(item, file_path, thumbnail_generation);
		}
	}

	enqueue_db_write(std::move(write));

	if (invalidate_summary && in_collection)
	{
		_async.invalidate_view(view_invalid::index_summary);
	}
}

void index_state::apply_scan_result(const df::index_folder_item_ptr& folder, const file_path file_path,
                                    const file_scan_result& sr, const core::date_t now,
                                    const core::date_t thumbnail_version, const bool load_thumb,
                                    const bool thumbnail_needed, const bool had_thumbnail,
                                    const std::weak_ptr<df::item_element>& item, const bool publish_to_item,
                                    const bool publish_item_update_immediately, const bool invalidate_summary,
                                    db_write_batch* writes, const bool clear_existing_hashes,
                                    const uint64_t thumbnail_generation, const surface_handoff handoff)
{
	const auto queue_write = [this, writes](item_db_write w)
	{
		if (writes) writes->add(std::move(w));
		else enqueue_db_write(std::move(w));
	};

	const auto found_file = find_file(folder->files, file_path.name());

	if (found_file == folder->files.end())
	{
		return;
	}

	files ff;

	if (sr.success)
	{
		core::scope_locked_inc l(scanning_items);
		const auto* const mt = files::file_type_from_name(file_path);
		const auto metadata = sr.to_props();
		const auto thumbnail_was_loaded = is_valid(sr.thumbnail_surface) || is_valid(sr.thumbnail_image);

		if (mt->has_trait(file_traits::video_metadata))
		{
			const auto file_folder = file_path.folder();
			derive_name_values(*metadata, file_path.file_name_without_extension(), file_folder.name(),
			                   file_folder.parent().name(), library_kind_of(file_folder));
		}

		item_db_write write;
		write.path = file_path;
		write.md = metadata;
		write.metadata_scanned = now;
		write.clear_hashes = clear_existing_hashes;

		df::const_image_ptr cover_art;
		df::const_image_ptr thumbnail_image;
		core::const_surface_ptr thumbnail_surface;

		// Indexing is metadata only. A thumbnail produced here was provisional anyway - it is stored
		// with no scan timestamp, so the visible-item pass replaced it on first display - and paying
		// to decode, scale and re-encode every item in the collection to get one made indexing far
		// and away the most expensive thing the application does. Visuals are acquired on demand.
		if (load_thumb && is_valid(sr.cover_art))
		{
			cover_art = sr.cover_art;
			const auto max_extent = setting.thumbnail_max_dimension;
			const auto cover_art_extent = cover_art->dimensions();

			// The bytes come straight out of an arbitrary container's attached-picture stream, so the
			// size is chosen by the file rather than by us: a small image padded to megabytes passes a
			// test on dimensions alone. assert_true evaluates nothing in Release, so the ceiling has to
			// be a gate or the index stores whatever it was handed.
			if (max_extent.cx < cover_art_extent.cx || max_extent.cy < cover_art_extent.cy ||
			    cover_art->data().size() >= core::two_fifty_six_k)
			{
				auto surf = ff.image_to_surface(cover_art, max_extent, false, {}, decode_intent::thumbnail);
				cover_art = ff.surface_to_thumbnail(surf);
			}

			if (is_valid(cover_art) && cover_art->data().size() < core::two_fifty_six_k)
			{
				write.cover_art = cover_art;
			}
			else
			{
				// A re-encode that is still over the ceiling is dropped rather than kept: the local is
				// what publish_thumbnail charges against the in-memory budget, so gating only the
				// database write would keep the oversized blob in the item.
				if (is_valid(cover_art)) core::log(__FUNCTION__, "cover art over the thumbnail ceiling");
				cover_art.reset();
			}
		}

		if (load_thumb && is_valid(sr.thumbnail_surface))
		{
			// fit_within is the ceiling test: a surface already inside it comes back untouched, so
			// there is nothing here to decide.
			auto surf = ff.fit_within(sr.thumbnail_surface, setting.thumbnail_max_dimension);
			thumbnail_image = ff.surface_to_thumbnail(surf);
			thumbnail_surface = surf;

			// Same ceiling as the two above, and a real gate for the same reason: assert_true evaluates
			// nothing in Release, so an encode that came back over the ceiling would reach both the
			// database row and the in-memory budget unchallenged.
			if (is_valid(thumbnail_image) && thumbnail_image->data().size() < core::two_fifty_six_k)
			{
				write.thumb = thumbnail_image;
			}
			else
			{
				if (is_valid(thumbnail_image)) core::log(__FUNCTION__, "thumbnail over the ceiling");
				thumbnail_image.reset();
				thumbnail_surface.reset();
			}
		}
		else if (load_thumb && is_valid(sr.thumbnail_image))
		{
			thumbnail_image = sr.thumbnail_image;

			if (is_valid(thumbnail_image))
			{
				const auto max_extent = setting.thumbnail_max_dimension;
				const auto thumb_extent = thumbnail_image->dimensions();

				// Same rule as the cover art above: these bytes are an embedded thumbnail stored verbatim
				// by the camera, so the size is the file's choice and a small image padded to megabytes
				// passes a test on dimensions alone.
				if (max_extent.cx < thumb_extent.cx || max_extent.cy < thumb_extent.cy ||
				    thumbnail_image->data().size() >= core::two_fifty_six_k)
				{
					// Planar where the surface is to be handed over to a renderer that samples YUV, so it is
					// the form staging would produce - and the encoder takes the planes as VP8 wants them.
					auto surf = ff.image_to_surface(thumbnail_image, max_extent, handoff == surface_handoff::planar, {},
					                                decode_intent::thumbnail);
					thumbnail_image = ff.surface_to_thumbnail(surf);
					thumbnail_surface = surf;
				}

				if (is_valid(thumbnail_image) && thumbnail_image->data().size() < core::two_fifty_six_k)
				{
					write.thumb = thumbnail_image;
				}
				else
				{
					if (is_valid(thumbnail_image)) core::log(__FUNCTION__, "thumbnail over the ceiling");
					thumbnail_image.reset();
					thumbnail_surface.reset();
				}
			}
			else
			{
				// Thumbnail decode produced an invalid image (corrupt file, unsupported format, etc.)
				thumbnail_image.reset();

				if (publish_to_item)
				{
					publish_thumbnail_failure(item, file_path, thumbnail_generation);
				}
			}
		}
		else if (load_thumb)
		{
			if (publish_to_item)
			{
				publish_thumbnail_failure(item, file_path, thumbnail_generation);
			}
		}

		if (sr.crc32c)
		{
			write.crc32c = sr.crc32c;
		}

		if (load_thumb && thumbnail_was_loaded)
		{
			write.thumb_scanned = thumbnail_version;
		}

		auto in_collection = false;
		const auto published = _items.update_file(file_path, [&](const df::index_folder_item_ptr& current_folder,
		                                                         const df::index_file_item& current_file)
		{
			const auto existing_crc = current_file.crc32c.load();

			if (clear_existing_hashes)
			{
				current_file.crc32c = 0;
				current_file.phash = nullptr;
			}

			const auto existing_metadata = current_file.metadata.load();

			if (existing_metadata && metadata)
			{
				metadata->sidecars = existing_metadata->sidecars;
				metadata->xmp = existing_metadata->xmp;
				// Playback position lives only in the index and database, so a rescan that
				// did not read it must carry it or the resume point is lost.
				metadata->media_position = existing_metadata->media_position;

				// docs/design.md#selection-and-viewing: so does a SID tune's length, which only the player finds,
				// while the file holds the bytes it was found in.
				if (mt->has_trait(file_traits::sid_tune) && sr.crc32c != 0 && sr.crc32c == existing_crc &&
				    existing_metadata->duration != 0)
				{
					metadata->duration = existing_metadata->duration;
				}
			}

			metadata->file_name = file_path.name();
			current_file.metadata.store(metadata);
			current_file.metadata_scanned = now;

			// Same guard as the database write above: scan_file only computes a CRC when it read the whole
			// file, so an ordinary thumbnail scan of a video answers zero. Storing that would clear a value
			// the database still holds and silently drop the item out of duplicate detection.
			if (sr.crc32c)
			{
				current_file.crc32c = sr.crc32c;
			}

			// search_presence is a hard rejection filter, so it must be refreshed with every
			// published metadata snapshot or a newly matching item stays invisible to search
			current_file.calc_search_presence();
			current_folder->update_search_presence(current_file);
			write.modified = current_file.file_modified;
			in_collection = current_folder->is_in_collection.load();
			return true;
		});

		if (!published) return;

		// For the immediate post-edit scan, metadata_scanned is stamped with the file's own
		// (handle-read) modified time. That makes needs_scan_impl (metadata_scanned <
		// file_modified) false both now - the cached file_modified is the older pre-edit mtime -
		// and after the background validate_folder refreshes file_modified to the same post-edit
		// mtime, so the queued background rescan is a no-op and never reopens the file BY NAME
		// (which could read stale SMB-cached bytes).

		if (publish_to_item)
		{
			if ((thumbnail_was_loaded || !had_thumbnail) && (is_valid(thumbnail_image) || is_valid(cover_art)))
			{
				core::assert_true(!is_valid(thumbnail_image) || thumbnail_image->data().size() < core::two_fifty_six_k);
				core::assert_true(!is_valid(cover_art) || cover_art->data().size() < core::two_fifty_six_k);

				// Stage as soon as the item that asked for this thumbnail has it: an unstaged
				// thumbnail cannot draw, so deferring to the end of the batch made a whole
				// screenful appear at once instead of filling in as each one decoded. Where the scan
				// already holds the surface the thumbnail was encoded from, in the form staging would
				// decode it to, the item takes that instead of waiting on the render queue for it.
				const auto adoptable = is_valid(thumbnail_surface) && is_valid(thumbnail_image) &&
				                       !is_valid(cover_art) &&
				                       (handoff == surface_handoff::planar
				                            ? thumbnail_surface->format() == core::pixel_format::nv12
				                            : handoff == surface_handoff::packed &&
				                                  core::is_packed(thumbnail_surface->format()));

				publish_thumbnail(item, file_path, thumbnail_image, cover_art,
				                  thumbnail_was_loaded ? thumbnail_version : core::date_t::null, thumbnail_generation,
				                  thumbnail_was_loaded, thumbnail_needed || publish_item_update_immediately,
				                  adoptable ? thumbnail_surface : nullptr);
			}
		}

		queue_write(std::move(write));

		if (invalidate_summary && in_collection)
		{
			_async.invalidate_view(view_invalid::index_summary);
		}
	}
	else
	{
		item_db_write write;
		write.path = file_path;
		// Stamped with the file's own modified time, not with now. Nothing was read, so a stamp in
		// the present would record this version as examined at a moment it never was - and any
		// later touch of the file that lands before that moment would then read as already scanned.
		// Against the file's own time the record says which version was attempted, and a file that
		// changes at all re-opens the question.
		const auto published = _items.update_file(file_path, [&](const df::index_folder_item_ptr&,
		                                                         const df::index_file_item& current_file)
		{
			write.metadata_scanned = current_file.file_modified.load();
			write.modified = current_file.file_modified;
			return true;
		});
		if (!published) return;
		queue_write(std::move(write));

		if (load_thumb && publish_to_item)
		{
			publish_thumbnail_failure(item, file_path, thumbnail_generation);
		}
	}
}

void index_state::scan_item(const df::index_folder_item_ptr& folder, const file_path file_path, const bool load_thumb,
                            const bool thumbnail_needed, const bool had_thumbnail, const bool scan_if_offline,
                            const std::weak_ptr<df::item_element>& item, const bool publish_to_item,
                            const file_type_ref ft, const bool force, const bool publish_item_update_immediately,
                            const bool invalidate_summary, db_write_batch* writes, const uint64_t thumbnail_generation)
{
	const auto now = core::utc_now();
	const auto found_file = find_file(folder->files, file_path.name());

	if (found_file != folder->files.end())
	{
		const auto& file = *found_file;
		const auto thumbnail_version = file.file_modified.load();

		if (force || needs_scan_impl(folder, file, thumbnail_needed, scan_if_offline))
		{
			if (!crash_files().is_known_crash_file(file_path))
			{
				core::assert_true(ft->can_cache());

				record_open_path record(crash_files(), file_path, core::utf8_cast(__FUNCTION__));

				if (file.flags && df::index_item_flags::is_offline)
				{
					// Cloud-only placeholder: never hydrate during indexing. Read cached
					// shell metadata/thumbnail instead. See scan_offline_item().
					scan_offline_item(folder, file_path, thumbnail_needed, item, publish_to_item, *found_file, now,
					                  invalidate_summary, thumbnail_generation);
				}
				else
				{
					files ff;
					const auto sr = ff.scan_file(file_path, load_thumb, ft, file.xmp(),
					                             setting.thumbnail_max_dimension);

					apply_scan_result(folder, file_path, sr, now, thumbnail_version, load_thumb, thumbnail_needed,
					                  had_thumbnail, item, publish_to_item, publish_item_update_immediately,
					                  invalidate_summary, writes, false, thumbnail_generation);
				}
			}
			else if (load_thumb && publish_to_item)
			{
				// Skipping silently would leave the tile blank, which reads as still loading rather
				// than as a file the app refuses to open. See docs/design.md system states.
				publish_thumbnail_failure(item, file_path, thumbnail_generation);
			}
		}

		if (publish_to_item && publish_item_update_immediately)
		{
			publish_item_update(item, file_path);
		}
	}
}

void index_state::scan_item(const df::item_element_ptr& i, const bool load_thumb, const bool scan_if_offline)
{
	const auto node = validate_folder(i->folder(), true, core::utc_now());

	// validate_folder answers null for a folder never indexed that cannot now be enumerated - an
	// ejected card, a dropped share, a directory that grants write but not list.
	if (!node.folder) return;

	scan_item(node.folder, i->path(), load_thumb, load_thumb && i->should_load_thumbnail(), i->has_thumb(),
	          scan_if_offline, i, true, i->file_type());
}

rescan_spec index_state::make_rescan_spec(const item_scan_request& request, const std::string_view xmp_sidecar,
                                          const bool want_image, const bool want_handle)
{
	rescan_spec spec;
	spec.wanted = true;
	spec.load_thumbnail = request.load_thumbnail;
	spec.want_image = want_image;
	spec.want_handle = want_handle;
	spec.file_type = request.file_type;
	spec.xmp_sidecar = xmp_sidecar;
	spec.max_thumb_size = setting.thumbnail_max_dimension;
	return spec;
}

void index_state::apply_scan_now(const item_scan_request& request, const file_scan_result& sr, const bool coherent,
                                 const core::date_t known_modified, const bool metadata_only)
{
	// Reuse the cached folder node - do NOT refresh from the filesystem here. A by-name refresh is
	// exactly the stale-read window we are avoiding; the scan already carries the authoritative
	// post-edit content.
	const auto node = validate_folder(request.folder, false, core::utc_now());
	if (!node.folder) return;
	const auto found_file = find_file(node.folder->files, request.path.name());

	if (found_file == node.folder->files.end())
	{
		return;
	}

	const auto revision_changed = coherent && found_file->file_modified.load() != known_modified;
	const auto modified_before = found_file->file_modified.load();
	const auto metadata_before = found_file->metadata.load();

	// A coherent scan came through the post-swap handle, so stamping both times from the file's own
	// modified time makes the later background rescan a no-op. The record's own modified time has to
	// advance with them: leaving it at the pre-edit value makes thumbnail_timestamp != file_modified,
	// which is what should_load_thumbnail() tests, so the "no-op" background rescan would re-read and
	// re-decode the file we just wrote.
	if (coherent)
	{
		const auto updated = _items.update_file(request.path, [known_modified](const df::index_folder_item_ptr&,
		                                                                       const df::index_file_item& file)
		{
			file.file_modified = known_modified;
			return true;
		});
		if (!updated) return;
	}

	const auto now = coherent ? known_modified : core::utc_now();
	const auto thumbnail_version = coherent ? known_modified : found_file->file_modified.load();

	apply_scan_result(node.folder, request.path, sr, now, thumbnail_version, request.load_thumbnail,
	                  request.thumbnail_needed, request.had_thumbnail, request.lifetime, true, true, true, nullptr,
	                  revision_changed, request.thumbnail_generation);

	// A write of metadata alone leaves the pixels its faces were measured on as they were: the face record is
	// stamped with the file's new time, and turned where only the declared orientation changed, whether face
	// search is on or off. A coherent write knows that time now; a patch in place learns it from the scan
	// that follows the write.
	if (metadata_only)
	{
		const auto metadata_after = find_item(request.path).metadata.load();
		pending_face_restamp pending;
		pending.from = modified_before;
		if (metadata_before) pending.orientation_from = metadata_before->orientation;
		pending.orientation_to = metadata_after ? metadata_after->orientation : pending.orientation_from;

		if (coherent)
		{
			if (modified_before != known_modified) restamp_face_record(request.path, pending, known_modified);
		}
		else
		{
			pending.written_ms = core::now_ms();
			core::exclusive_lock lock(_face_restamps_rw);
			_face_restamps[request.path] = pending;
			_has_face_restamps = true;
		}
	}

	publish_item_update(request.lifetime, request.path);
}

void index_state::restamp_face_record(const core::file_path path, const pending_face_restamp& pending,
                                      const core::date_t to)
{
	item_db_write write;
	write.path = path;
	write.restamp_faces = item_db_write::face_restamp{pending.from, to, pending.orientation_from,
	                                                  pending.orientation_to};
	enqueue_db_write(std::move(write));
	_faces->restamp(path, pending.from, to, pending.orientation_from, pending.orientation_to);
	// The marks the user put on its faces turn with it, whether face search is on or off.
	_faces->book().turned(path, pending.orientation_from, pending.orientation_to);
}

void index_state::spend_face_restamps(const df::index_folder_item_ptr& folder,
                                      const std::span<const core::file_path> paths)
{
	if (!_has_face_restamps.load()) return;

	// The scan that follows a write comes once the whole batch is written; one that comes later than this is not
	// that scan, and the picture is read again instead.
	constexpr int64_t lapse_ms = 30ll * 60 * 1000;
	const auto cutoff_ms = core::now_ms() - lapse_ms;
	std::vector<std::pair<core::file_path, pending_face_restamp>> spent;
	{
		core::exclusive_lock lock(_face_restamps_rw);
		std::erase_if(_face_restamps, [cutoff_ms](const auto& entry) { return entry.second.written_ms < cutoff_ms; });

		for (const auto path : paths)
		{
			const auto found = _face_restamps.find(path);
			if (found == _face_restamps.end()) continue;
			spent.emplace_back(path, found->second);
			_face_restamps.erase(found);
		}

		_has_face_restamps = !_face_restamps.empty();
	}

	for (const auto& [path, pending] : spent)
	{
		const auto file = find_file(folder->files, path.name());
		if (file == folder->files.end()) continue;
		const auto modified = file->file_modified.load();
		if (modified.is_valid() && modified != pending.from) restamp_face_record(path, pending, modified);
	}
}

bool index_state::apply_write_scan(const item_scan_request& request, const file_update_result& result,
                                   const bool metadata_only)
{
	if (!result.success() || !result.scanned)
	{
		return true;
	}

	apply_scan_now(request, result.scan, result.coherent, core::date_t(result.modified), metadata_only);
	return false;
}

bool index_state::needs_scan(const df::item_element_ptr& item) const
{
	const auto id = item->path();
	const auto found_folder = _items.find(id.folder());

	if (found_folder)
	{
		const auto found_file = find_file(found_folder->files, id.name());

		if (found_file != found_folder->files.end())
		{
			return needs_scan_impl(found_folder, *found_file, false, false);
		}
	}

	return true;
}

df::index_file_item index_state::find_item(const core::file_path id) const
{
	const auto found_folder = _items.find(id.folder());

	if (found_folder)
	{
		const auto found_file = find_file(found_folder->files, id.name());

		if (found_file != found_folder->files.end())
		{
			return *found_file;
		}
	}

	return {};
}

df::index_file_item index_state::find_scanned_item(const core::file_path id) const
{
	const auto found_folder = _items.find(id.folder());
	if (!found_folder) return {};

	const auto found_file = find_file(found_folder->files, id.name());
	if (found_file == found_folder->files.end() || needs_scan_impl(found_folder, *found_file, false, false)) return {};

	return *found_file;
}

bool index_state::is_collection_search(const df::search_t& search) const
{
	for (const auto& sel : search.selectors())
	{
		if (!is_in_collection(sel.folder()))
		{
			return false;
		}
	}

	return true;
}

void index_state::save_media_position(const core::file_path id, const double media_position)
{
	// The index copy is what a rescan carries forward and what a new item element resumes from.
	// Saving only the row left that copy at the position loaded at startup, and the next rescan of the
	// file wrote it back over the one just saved. Published like any metadata: cloned and finished
	// outside the lock, then swapped in only over the snapshot it was cloned from.
	for (auto attempt = 0; attempt < 3; ++attempt)
	{
		prop::item_metadata_ptr current;
		_items.update_file(id, [&current](const df::index_folder_item_ptr&, const df::index_file_item& file)
		{
			current = file.metadata.load();
			return false;
		});

		if (!current || core::equiv(current->media_position, media_position)) break;

		auto updated = std::make_shared<prop::item_metadata>(*current);
		updated->media_position = media_position;

		auto published = false;
		_items.update_file(id, [&](const df::index_folder_item_ptr&, const df::index_file_item& file)
		{
			auto expected = current;
			published = file.metadata.compare_exchange_strong(expected, updated);
			return published;
		});

		if (published) break;
	}

	item_db_write write;
	write.path = id;
	write.media_position = media_position;
	enqueue_db_write(std::move(write));
}

void index_state::save_sid_tune_length(std::weak_ptr<df::item_element> item, const core::file_path id,
                                       const index_file_revision revision, const int song, const double seconds)
{
	const auto duration = static_cast<uint16_t>(std::clamp(core::round(seconds), 1, 0xFFFF));
	item_db_write write;

	// Published as a playback position is, over the snapshot it was cloned from, and only to the revision the tune
	// was opened at: a file changed since may hold another tune.
	for (auto attempt = 0; attempt < 3 && !write.md.has_value(); ++attempt)
	{
		prop::item_metadata_ptr current;
		_items.update_file(id, [&](const df::index_folder_item_ptr&, const df::index_file_item& file)
		{
			if (revision_of(file) == revision) current = file.metadata.load();
			return false;
		});

		if (!current || (song != 0 && song != current->track.x) || current->duration == duration) return;

		auto updated = std::make_shared<prop::item_metadata>(*current);
		updated->duration = duration;

		_items.update_file(id, [&](const df::index_folder_item_ptr& folder, const df::index_file_item& file)
		{
			auto expected = current;
			if (!(revision_of(file) == revision) || !file.metadata.compare_exchange_strong(expected, updated))
				return false;

			file.calc_search_presence();
			folder->update_search_presence(file);
			write.md = updated;
			// The row keeps the stamp of the scan it holds; a write without one reads as a file never scanned.
			write.metadata_scanned = file.metadata_scanned.load();
			return true;
		});
	}

	if (!write.md.has_value()) return;

	write.path = id;
	enqueue_db_write(std::move(write));

	// The item takes the length before the listing sorts again, so a sort by duration places it by what it lasts.
	_async.queue_ui([this, item = std::move(item), id]
	{
		const auto current_item = item.lock();
		if (!current_item || current_item->path() != id) return;

		const auto current_info = find_item(id);
		if (current_info.name == id.name() && current_item->update(id, current_info))
		{
			_async.invalidate_view(view_invalid::group_layout | view_invalid::view_layout | view_invalid::view_redraw);
		}
	});
}

void index_state::save_crc(const core::file_path id, const index_file_revision revision, const uint32_t crc)
{
	_async.queue_async(async_queue::work, [this, id, revision, crc]
	{
		const auto published = _items.update_file(id,
		                                          [&](const df::index_folder_item_ptr& folder,
		                                              const df::index_file_item& file)
		{
			// The checksum describes the bytes that were read. A file replaced while it was being read
			// is a different file at the same name, so the checksum is dropped rather than attached to
			// content it does not describe.
			if (!(revision_of(file) == revision)) return false;

			file.crc32c = crc;
			file.calc_search_presence();
			folder->update_search_presence(file);
			return true;
		},
		                                          index_items::file_change::derived);
		if (!published) return;

		item_db_write write;
		write.path = id;
		write.crc32c = crc;
		enqueue_db_write(std::move(write));
	});
}

void index_state::save_phash(const core::file_path id, const index_file_revision revision,
                             const crypto::phash_rotations& phash, const bool persist)
{
	std::vector<phash_result> one;
	one.emplace_back(id, revision, phash, persist);
	save_phashes(std::move(one));
}

void index_state::save_phashes(std::vector<phash_result> hashes, const bool continue_predictions)
{
	if (hashes.empty() && !continue_predictions) return;

	// Verified and published on one hop, and the database row written only for what survived: a
	// write enqueued ahead of the check would persist a hash the index had already refused.
	_async.queue_async(async_queue::work, [this, hashes = std::move(hashes), continue_predictions]
	{
		std::vector<item_db_write> writes;
		writes.reserve(hashes.size());

		for (const auto& result : hashes)
		{
			const auto picture_hashes = df::make_picture_hashes(result.rotations);
			const auto found = _items.update_file(result.path,
			                                      [&](const df::index_folder_item_ptr&, const df::index_file_item& file)
			{
				if (!(revision_of(file) == result.revision)) return false;
				// Published as complete sets, so the walk never sees a picture with some
				// orientations filled in.
				file.phash = picture_hashes;
				return true;
			}, index_items::file_change::derived);

			if (found && result.persist)
			{
				item_db_write write;
				write.path = result.path;
				write.phash = result.rotations;
				writes.emplace_back(std::move(write));
			}
			else if (!found)
			{
				// The database write is an update keyed on an existing row, so a path the collection
				// no longer holds at this revision keeps no hash and is decoded again when asked.
				core::bump(df::index_perf.phash_unpersisted);
			}
		}

		enqueue_db_writes(std::move(writes));

		if (continue_predictions && !platform::is_closing())
		{
			queue_update_predictions();
		}
	});
}

void index_state::save_thumbnail(const core::file_path id, const df::const_image_ptr& thumbnail_image,
                                 const df::const_image_ptr& cover_art, const core::date_t scan_timestamp)
{
	item_db_write write;
	write.path = id;

	if (is_valid(thumbnail_image))
	{
		write.thumb = thumbnail_image;
	}

	if (is_valid(cover_art))
	{
		write.cover_art = cover_art;
	}

	write.thumb_scanned = scan_timestamp;
	enqueue_db_write(std::move(write));
}

/////////////////////////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////////////////////////
/////////////////////////////////////////////////////////////////////////////

void index_state::index_roots(core::index_roots roots, core::unique_folders without_subfolders)
{
	// Only a root leaves its subfolders out; a folder below one is reached as the roots above it decide.
	core::unique_folders roots_without_subfolders;

	for (const auto& folder : without_subfolders)
	{
		if (roots.folders.contains(folder)) roots_without_subfolders.emplace(folder);
	}

	_fully_loaded = false;
	_collection_discovery_complete = false;
	{
		core::exclusive_lock lock(_summary_rw);
		std::swap(_summary._roots, roots);
		std::swap(_summary._roots_without_subfolders, roots_without_subfolders);
	}
}

bool index_state::library_kinds(std::vector<std::pair<core::folder_path, prop::library_kind>> kinds)
{
	core::exclusive_lock lock(_summary_rw);
	if (_summary._library_kinds == kinds) return false;
	std::swap(_summary._library_kinds, kinds);
	_rederive_pending = true;
	return true;
}

prop::library_kind index_state::library_kind_of(const core::folder_path folder) const
{
	core::shared_lock lock(_summary_rw);
	const auto& kinds = _summary._library_kinds;
	if (kinds.empty() || folder.is_empty()) return prop::library_kind::automatic;

	for (auto ancestor = folder;; ancestor = ancestor.parent())
	{
		for (const auto& [path, kind] : kinds)
		{
			if (path == ancestor) return kind;
		}

		if (ancestor.parent() == ancestor) return prop::library_kind::automatic;
	}
}

bool index_state::rederive_name_values(const core::cancel_token& token)
{
	if (!_rederive_pending.exchange(false)) return false;

	auto any_changed = false;

	for (const auto& [folder_path, folder] : _items.all_folders())
	{
		if (token.is_cancelled())
		{
			// Cut short by another index update, which makes the pass again.
			_rederive_pending = true;
			break;
		}

		if (!folder) continue;

		const auto library = library_kind_of(folder_path);
		const auto folder_name = folder_path.name();
		const auto parent_name = folder_path.parent().name();

		for (const auto& file : folder->files)
		{
			if (!file.ft || !file.ft->has_trait(file_traits::video_metadata)) continue;

			const auto existing = file.metadata.load();
			if (!existing) continue;

			auto updated = std::make_shared<prop::item_metadata>(*existing);
			const auto name = file.name.sv();
			const auto ext_pos = core::find_ext(name);
			derive_name_values(*updated, ext_pos == std::string_view::npos ? name : name.substr(0, ext_pos),
			                   folder_name, parent_name, library);

			if (updated->kind == existing->kind && updated->dates == existing->dates &&
			    updated->from_name == existing->from_name && updated->title == existing->title &&
			    updated->show == existing->show && updated->year == existing->year)
				continue;

			// Published only over the snapshot it was derived from: a scan that landed meanwhile is newer, and one
			// landing now must not be overwritten between the test and the store.
			const auto published = _items.update_file(folder_path.combine_file(file.name),
			                                          [&](const df::index_folder_item_ptr& current_folder,
			                                              const df::index_file_item& current_file)
			{
				auto expected = existing;
				if (!current_file.metadata.compare_exchange_strong(expected, updated)) return false;
				current_file.calc_search_presence();
				current_folder->update_search_presence(current_file);
				return true;
			});

			any_changed |= published;
		}
	}

	if (any_changed)
	{
		_async.invalidate_view(view_invalid::index_summary | view_invalid::refresh_items);
	}

	return any_changed;
}

void index_state::index_folders(core::cancel_token token, const bool scan_collection)
{
	if (!scan_collection)
	{
		_fully_loaded = false;
		_collection_discovery_complete = false;
		_folders_indexed = true;
		return;
	}

	core::scope_locked_inc l(detecting);
	const auto permit = _faces->scan_io().start_index();
	if (!permit) return;
	core::index_roots roots;
	core::unique_folders without_subfolders;

	{
		core::shared_lock lock(_summary_rw);
		roots = _summary._roots;
		without_subfolders = _summary._roots_without_subfolders;
	}

	const auto now = core::utc_now();
	std::vector<core::folder_path> folders(roots.folders.begin(), roots.folders.end());
	core::unique_folders unique_folder_paths(folders.cbegin(), folders.cend());

	index_histograms histograms;
	int count = 0;
	int indexed_count = 0;
	int picture_count = 0;
	int video_count = 0;
	stats.index_folder_count = 0;
	auto next_histogram_publish_ms = core::now_ms();
	auto exhausted = unique_folder_paths.size() > max_folders_to_index;
	std::vector<core::folder_path> failed_enumerations;
	core::unique_folders revisited;
	// Folders the walk has validated and recorded. The fix-up below restores only folders it could not
	// reach, so it never records a folder's files twice.
	core::unique_folders counted;
	// Children the walk found excluded, the only folders the reconciliation below leaves marked so.
	core::unique_folders excluded_folders;
	auto contents_changed = false;
	auto membership_changed = false;

	while (!folders.empty() && !token.is_cancelled())
	{
		if (token.is_cancelled())
		{
			break;
		}

		auto folder_path = folders.back();
		folders.pop_back();

		if (!is_excluded(roots, folder_path))
		{
			const auto node = validate_folder(folder_path, true, now);

			// The node may predate the file system - a database-loaded one lists no subfolders yet - so
			// the folder is walked again once the rest of the collection has been. A second deferral
			// walks the node as it stands, and the subtree it may not list is kept like a failed
			// enumeration's rather than swept.
			if (node.deferred && revisited.emplace(folder_path).second)
			{
				folders.insert(folders.begin(), folder_path);
				continue;
			}

			if (node.enumeration_failed || node.deferred) failed_enumerations.emplace_back(folder_path);
			if (!node.folder) continue;
			contents_changed |= node.was_updated;
			membership_changed |= !node.folder->is_in_collection.exchange(true);

			for (const auto& file : node.folder->files)
			{
				histograms.record(_locations, file, core::file_path(folder_path, file.name));

				if (file.ft->is_media())
				{
					count += 1;
				}
				if (file.ft->can_cache()) ++indexed_count;
				if (file.ft->has_trait(file_traits::bitmap)) ++picture_count;
				if (file.ft->group == &file_group::video) ++video_count;
			}

			counted.emplace(folder_path);

			// A folder the walk came down to passes its subfolders on, as does a root unless it is taken without
			// them - and even then where another root reaches through it, since membership is the union of the
			// roots. Roots are never queued again as subfolders, so only one of them needs the question asked.
			const auto takes_subfolders = !without_subfolders.contains(folder_path) ||
			                              collection_takes_subfolders(roots, without_subfolders, folder_path);

			// See the comment at the other folders_snapshot() call sites: the returned shared_ptr must
			// outlive the loop, not just the range-for initializer.
			const auto folders_snapshot = node.folder->folders_snapshot();

			for (const auto& sub_folder : *folders_snapshot)
			{
				const auto sub_folder_path = folder_path.combine(sub_folder->name);
				const auto is_excluded = core::is_excluded(roots, sub_folder_path);

				if (takes_subfolders && !unique_folder_paths.contains(sub_folder_path) && !is_excluded)
				{
					if (unique_folder_paths.size() < max_folders_to_index)
					{
						folders.emplace_back(sub_folder_path);
						unique_folder_paths.emplace(sub_folder_path);
						++stats.index_folder_count;
					}
					else
					{
						exhausted = true;
					}
				}

				sub_folder->is_excluded = is_excluded;
				if (is_excluded) excluded_folders.emplace(sub_folder_path);
			}
		}

		// Histogram snapshots are large; rate-limit progress copies while always publishing the final state below.
		// Only the first walk shows progress: a re-walk counting up from zero showed the collection
		// emptying on every Refresh, device change and resume.
		const auto current_ms = core::now_ms();
		if (!_folders_indexed && current_ms >= next_histogram_publish_ms)
		{
			index_histograms_const_ptr histogram_snapshot = std::make_shared<index_histograms>(histograms);
			{
				core::exclusive_lock lock(_summary_rw);
				_summary._histograms.swap(histogram_snapshot);
			}
			_async.invalidate_view(view_invalid::sidebar_file_types_and_dates | view_invalid::tooltip);
			next_histogram_publish_ms = current_ms + 100;
		}
	}

	for (const auto& cached : _items.all_folders())
	{
		if (counted.contains(cached.first)) continue;

		const auto under_failed_enumeration = std::ranges::any_of(failed_enumerations,
		                                                          [&cached](const core::folder_path failed)
		{ return core::folder_contains(failed.text().sv(), cached.first.text().sv()); });

		if (!under_failed_enumeration) continue;
		if (!collection_includes_folder(roots, without_subfolders, cached.first)) continue;

		membership_changed |= !cached.second->is_in_collection.exchange(true);
		unique_folder_paths.emplace(cached.first);

		for (const auto& file : cached.second->files)
		{
			histograms.record(_locations, file, core::file_path(cached.first, file.name));

			if (file.ft->is_media())
			{
				count += 1;
			}
			if (file.ft->can_cache()) ++indexed_count;
			if (file.ft->has_trait(file_traits::bitmap)) ++picture_count;
			if (file.ft->group == &file_group::video) ++video_count;
		}
	}

	const auto discovery_complete = !token.is_cancelled() && !exhausted;
	_collection_discovery_complete = discovery_complete;

	if (discovery_complete)
	{
		std::vector<core::folder_path> stale_cached_folders;

		// A member folder by the declaration that the walk did not find, and not below a folder it could not
		// list, is gone from the disk. One the declaration leaves out stays known, as a visited folder is.
		for (const auto& cached : _items.all_folders())
		{
			if (unique_folder_paths.contains(cached.first)) continue;
			if (!collection_includes_folder(roots, without_subfolders, cached.first)) continue;

			const auto under_failed_enumeration = std::ranges::any_of(failed_enumerations,
			                                                          [&cached](const core::folder_path failed)
			{ return core::folder_contains(failed.text().sv(), cached.first.text().sv()); });

			if (!under_failed_enumeration) stale_cached_folders.emplace_back(cached.first);
		}

		_items.erase(stale_cached_folders);

		stats.media_item_count = count;
		stats.index_item_count = indexed_count;
		stats.picture_item_count = picture_count;
		stats.video_item_count = video_count;

		_async.queue_database([cached_items = all_indexed_items()](const database& db) { db.clean(cached_items); });
	}

	// Membership is settled here, once the walk has finished, instead of being cleared before it
	// started: a cleared index answered every search, count, duplicate and summary pass that ran during
	// the walk from part of the collection. A cancelled walk leaves this to the walk replacing it.
	if (!token.is_cancelled())
	{
		for (const auto& [path, folder] : _items.all_folders())
		{
			const auto member = unique_folder_paths.contains(path);
			membership_changed |= folder->is_in_collection.exchange(member) != member;
			folder->is_excluded = excluded_folders.contains(path);
		}
	}

	// A cancelled re-walk keeps what it would have replaced. The walk replacing it publishes no
	// progress, so a partial answer would stand until that one finished.
	const auto publish = !token.is_cancelled() || !_folders_indexed;

	if (publish)
	{
		stats.index_folder_count = static_cast<int>(unique_folder_paths.size());
		std::shared_ptr<const core::unique_folders> folders_snapshot = std::make_shared<core::unique_folders>(
			std::move(unique_folder_paths));
		core::exclusive_lock lock(_summary_rw);
		_summary._distinct_folders.swap(folders_snapshot);
	}

	core::unique_folders distinct_prime_folders;

	for (const auto& r : roots.folders)
	{
		distinct_prime_folders.emplace(r);
	}

	for (const auto& d : platform::drives())
	{
		distinct_prime_folders.emplace(core::folder_path(d.name));
	}

	std::shared_ptr<const core::unique_folders> prime_folders_snapshot = std::make_shared<core::unique_folders>(
		std::move(distinct_prime_folders));
	index_histograms_const_ptr histogram_snapshot = std::make_shared<index_histograms>(std::move(histograms));

	{
		core::exclusive_lock lock(_summary_rw);
		_summary._distinct_prime_folders.swap(prime_folders_snapshot);
		if (publish) _summary._histograms.swap(histogram_snapshot);
	}

	// Files gone or added, folders joining or leaving the collection: duplicate sets and the summary
	// move with them, and nothing else recomputes them after a walk.
	if (!token.is_cancelled() && (contents_changed || membership_changed))
	{
		_async.invalidate_view(view_invalid::index_summary);
	}

	_folders_indexed = true;
}

static void scan_trim(std::string& s)
{
	// Spaces, and the hyphens a release group or an episode range leaves at either end.
	const auto keep = [](const char c)
	{
		return c != ' ' && c != '\t' && c != '\n' && c != '\v' && c != '\f' && c != '\r' && c != '-';
	};

	s.erase(s.begin(), std::ranges::find_if(s, keep));
	s.erase(std::find_if(s.rbegin(), s.rend(), keep).base(), s.end());
}

// Release names are read from their words, the way the scene writes them: Show.S01E02.Title.1080p is an
// episode, Show.2024.01.07.Title.720p a dated one and Title.2024.1080p a film. It is pure string work, run by
// the scan and load workers for every video, so it uses no regular expressions.

using name_word_set = core::hash_set<std::string_view, core::ihash, core::ieq>;

static bool name_is_space(const char c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r';
}

static bool name_is_digit(const char c)
{
	return c >= '0' && c <= '9';
}

static bool name_is_letter(const char c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static char name_lower(const char c)
{
	return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

static bool name_all_digits(const std::string_view s)
{
	return !s.empty() && std::ranges::all_of(s, name_is_digit);
}

// Only ever given digits already checked, and never more than five of them.
static int name_to_int(const std::string_view digits)
{
	auto value = 0;
	for (const auto c : digits) value = value * 10 + (c - '0');
	return value;
}

// The number written in at most max_digits digits at s[i], moving i past it: -1 for no digits or too many.
static int name_read_number(const std::string_view s, size_t& i, const size_t max_digits)
{
	const auto start = i;
	auto value = 0;

	while (i < s.size() && name_is_digit(s[i]))
	{
		if (i - start == max_digits) return -1;
		value = value * 10 + (s[i] - '0');
		++i;
	}

	return i == start ? -1 : value;
}

// 19xx and 20xx: the years a release name gives.
static bool name_is_year(const std::string_view s)
{
	return s.size() == 4 && name_all_digits(s) && ((s[0] == '1' && s[1] == '9') || (s[0] == '2' && s[1] == '0'));
}

static bool name_is_month(const std::string_view s)
{
	return s.size() == 2 &&
	       ((s[0] == '0' && s[1] >= '1' && s[1] <= '9') || (s[0] == '1' && s[1] >= '0' && s[1] <= '2'));
}

static bool name_is_day(const std::string_view s)
{
	return s.size() == 2 && name_all_digits(s) &&
	       ((s[0] == '0' && s[1] != '0') || s[0] == '1' || s[0] == '2' || (s[0] == '3' && s[1] <= '1'));
}

// 1920x1080: a frame size, which no title contains.
static bool name_is_dimensions(const std::string_view t)
{
	size_t i = 0;
	while (i < t.size() && name_is_digit(t[i])) ++i;
	const auto width_digits = i;
	if (width_digits < 3 || width_digits > 5 || i >= t.size() || name_lower(t[i]) != 'x') return false;

	const auto height_start = ++i;
	while (i < t.size() && name_is_digit(t[i])) ++i;
	const auto height_digits = i - height_start;
	if (height_digits < 3 || height_digits > 5 || i != t.size()) return false;

	return name_to_int(t.substr(0, width_digits)) >= 320 && name_to_int(t.substr(height_start, height_digits)) >= 200;
}

// Tags that end a title wherever they stand: resolutions, codecs, sources and release flags.
static const name_word_set& name_hard_tags()
{
	static const name_word_set words{
		// clang-format off
		"480p", "720p", "720", "1080p", "1080", "1440p", "1440", "2160p", "2160", "4320p", "4320", "4k", "8k", "uhd",
		"hdtv", "x264", "x265", "h264", "h265", "hevc", "av1", "ac3", "eac3", "ddp", "dts", "aac", "brrip", "bdrip",
		"bluray", "hdrip", "dvdrip", "web", "webdl", "webrip", "pdtv", "dvdscr", "xvid", "hdr", "hdr10", "hdr10plus",
		"dv", "dolbyvision", "remux", "proper", "repack", "internal", "unrated", "10bit", "extended", "5.1", "7.1",
		// clang-format on
	};

	return words;
}

// Language, edition and format tags. Before a year or an episode marker these are words - The German Doctor,
// Polish wedding 2010, Limited edition 2001 - so they end a title only after one, and only in a release name.
static const name_word_set& name_soft_tags()
{
	static const name_word_set words{
		// clang-format off
		"german", "french", "truefrench", "multi", "multisubs", "dubbed", "subbed", "subfrench", "vostfr", "nordic",
		"swedish", "danish", "norwegian", "finnish", "dutch", "flemish", "spanish", "castellano", "latino", "italian",
		"polish", "czech", "slovak", "russian", "ukrainian", "hungarian", "turkish", "korean", "japanese", "chinese",
		"portuguese", "hindi", "icelandic", "estonian", "latvian", "lithuanian", "romanian", "bulgarian", "croatian",
		"serbian", "slovenian", "greek", "hebrew", "arabic", "thai", "vff", "vfq", "vfi", "swesub", "nlsub", "dksub",
		"fisub", "nosub", "plsub", "engsub", "dl", "pl", "latin", "ger", "ita", "spa", "kor", "jap", "rus",
		"remastered", "uncut", "uncensored", "limited", "theatrical", "imax", "dc", "3d", "hybrid", "dirfix",
		"nfofix", "samplefix", "syncfix", "subfix", "prooffix", "rerip", "readnfo", "ws", "fs", "docu", "doku", "stv",
		"dsr", "hlg", "dovi", "sdr", "ddp5", "ddp2", "dd5", "dd2", "atmos", "truehd", "dtshd", "opus", "aac2",
		"hdtvrip", "webhd", "uhd2bd", "1080i", "anime", "alternative", "criterion", "openmatte", "restored",
		"colorized", "pal", "ntsc", "dvb", "retail", "svcd", "cz", "ahdtv", "tvrip", "dsrip",
		// clang-format on
	};

	return words;
}

// Tags no title ever contains: resolutions, codecs and disc or broadcast sources. One marks a release name,
// and in a film's name the last year ahead of the first of them is its release year.
static const name_word_set& name_strong_tags()
{
	static const name_word_set words{
		// clang-format off
		"480p", "576p", "720p", "1080p", "1080i", "1440p", "2160p", "4320p", "x264", "x265", "h264", "h265", "hevc",
		"avc", "xvid", "divx", "av1", "bluray", "bdrip", "brrip", "bdremux", "remux", "dvdrip", "dvdr", "hdtv",
		"hdtvrip", "webrip", "webdl", "hdrip", "pdtv", "sdtv", "uhd", "4k",
		// clang-format on
	};

	return words;
}

struct name_episode
{
	int season = 0;
	int episode = 0;
	int episode_of = 0;
};

// S01E02, with seasons and episodes of up to four digits (S235E09, S01E1001). S03E00 is a special, and a
// double episode, S10E21E22 or S01E01-E02, reads as its first.
static bool name_match_sxxeyy(const std::string_view t, name_episode& out)
{
	if (t.empty() || name_lower(t[0]) != 's') return false;

	size_t i = 1;
	const auto season = name_read_number(t, i, 4);
	if (season < 0 || i >= t.size() || name_lower(t[i]) != 'e') return false;
	++i;
	const auto episode = name_read_number(t, i, 4);
	if (episode < 0) return false;

	while (i < t.size())
	{
		if (t[i] == '-') ++i;
		if (i >= t.size() || name_lower(t[i]) != 'e') return false;
		++i;
		if (name_read_number(t, i, 4) < 0) return false;
	}

	out = {season, episode, 0};
	return true;
}

// 02of10: one part of a numbered series.
static bool name_match_part_of(const std::string_view t, name_episode& out)
{
	size_t i = 0;
	const auto episode = name_read_number(t, i, 3);
	if (episode < 0 || i + 2 > t.size() || name_lower(t[i]) != 'o' || name_lower(t[i + 1]) != 'f') return false;
	i += 2;
	const auto of = name_read_number(t, i, 3);
	if (of < 0 || i != t.size() || episode == 0 || episode > of || of > 255) return false;

	out = {0, episode, of};
	return true;
}

// 1x02, as some groups write a season and episode.
static bool name_match_season_x(const std::string_view t, name_episode& out)
{
	size_t i = 0;
	const auto season = name_read_number(t, i, 2);
	if (season < 0 || i >= t.size() || name_lower(t[i]) != 'x') return false;
	++i;
	const auto episode = name_read_number(t, i, 3);
	if (episode <= 0 || episode > 255 || i != t.size()) return false;

	out = {season, episode, 0};
	return true;
}

// E426: an episode numbered without a season, as anime and long-running shows number them.
static bool name_match_bare_episode(const std::string_view t, name_episode& out)
{
	if (t.empty() || name_lower(t[0]) != 'e') return false;

	size_t i = 1;
	const auto episode = name_read_number(t, i, 4);
	if (episode <= 0 || i != t.size()) return false;

	out = {0, episode, 0};
	return true;
}

static std::optional<name_episode> name_parse_episode(const std::string_view t)
{
	name_episode e;
	if (name_match_sxxeyy(t, e) || name_match_part_of(t, e) || name_match_season_x(t, e) ||
	    name_match_bare_episode(t, e))
		return e;
	return std::nullopt;
}

// s?\d+[ex]\d+, or with require_s s\d+e\d+: a side of an episode range like S04E11-12 or S02E13-S03E04.
static bool name_is_episode_like(const std::string_view w, const bool require_s)
{
	size_t i = 0;
	if (i < w.size() && name_lower(w[i]) == 's') ++i;
	else if (require_s) return false;

	const auto first = i;
	while (i < w.size() && name_is_digit(w[i])) ++i;
	if (i == first || i >= w.size()) return false;

	const auto marker = name_lower(w[i]);
	if (marker != 'e' && (marker != 'x' || require_s)) return false;

	const auto second = ++i;
	while (i < w.size() && name_is_digit(w[i])) ++i;
	return i > second && i == w.size();
}

// A.B.C: single letters joined by single dots.
static bool name_is_dotted_letters(const std::string_view w)
{
	if (w.size() < 3 || w.size() % 2 == 0) return false;

	for (size_t i = 0; i < w.size(); ++i)
	{
		if (i % 2 == 0 ? !name_is_letter(w[i]) : w[i] != '.') return false;
	}

	return true;
}

static bool name_is_pre_title_stop(const std::string_view t)
{
	return t == "(" || t == "[" || t == "-";
}

// The words of a name. "(", "[", "]", ")" and "-" are words of their own; runs of spaces, "_" and "." only
// separate. A hyphenated word (X-Men, 8-Bit) and a dotted abbreviation (S.W.A.T, Chicago.P.D) stay whole.
static std::vector<std::string> name_tokens(const std::string_view name)
{
	// Text and separators alternating, text first and last: text, separator, text, ..., text.
	std::vector<std::string> parts;
	size_t start = 0;
	size_t i = 0;

	while (i < name.size())
	{
		const auto c = name[i];
		size_t separator = 0;

		if (name_is_space(c))
		{
			separator = 1;
			while (i + separator < name.size() && name_is_space(name[i + separator])) ++separator;
		}
		else if (c == '_' || c == '-' || c == '.' || c == '(' || c == '[' || c == ']' || c == ')')
		{
			separator = 1;
		}

		if (separator == 0)
		{
			++i;
			continue;
		}

		parts.emplace_back(name.substr(start, i - start));
		parts.emplace_back(name.substr(i, separator));
		i += separator;
		start = i;
	}

	parts.emplace_back(name.substr(start));

	// A hyphen with text tight on both sides joins one word, unless the left side is a release tag or the
	// right side ends the name - x264-GROUP and Title-GROUP stay apart - or either side is an episode marker
	// or a number, so S04E11-12 and 2023-11-09 keep their parts.
	std::vector<std::string> hyphenated;
	hyphenated.reserve(parts.size());
	hyphenated.emplace_back(std::move(parts[0]));

	for (size_t k = 1; k + 1 < parts.size(); k += 2)
	{
		auto& separator = parts[k];
		auto& text = parts[k + 1];
		auto& left = hyphenated.back();
		const auto more_follows = k + 2 < parts.size();
		const auto is_tag = name_hard_tags().contains(left) || name_soft_tags().contains(left);
		const auto episode_side = name_is_episode_like(left, false) || name_all_digits(text) ||
		                          name_is_episode_like(text, true);

		if (separator == "-" && !left.empty() && !text.empty() && more_follows && !is_tag && !episode_side &&
		    !(name_all_digits(left) && name_all_digits(text)))
		{
			left += '-';
			left += text;
		}
		else
		{
			hyphenated.emplace_back(std::move(separator));
			hyphenated.emplace_back(std::move(text));
		}
	}

	std::vector<std::string> joined;
	joined.reserve(hyphenated.size());
	joined.emplace_back(std::move(hyphenated[0]));

	for (size_t k = 1; k + 1 < hyphenated.size(); k += 2)
	{
		auto& separator = hyphenated[k];
		auto& text = hyphenated[k + 1];
		auto& left = joined.back();
		const auto last_dot = left.rfind('.');
		const auto last = last_dot == std::string::npos ? std::string_view(left)
		                                                : std::string_view(left).substr(last_dot + 1);

		if (separator == "." && text.size() == 1 && name_is_letter(text[0]) && last.size() == 1 &&
		    name_is_letter(last[0]) && (left.size() == 1 || name_is_dotted_letters(left)))
		{
			left += '.';
			left += text;
		}
		else
		{
			joined.emplace_back(std::move(separator));
			joined.emplace_back(std::move(text));
		}
	}

	std::vector<std::string> tokens;
	tokens.reserve(joined.size());

	for (auto& part : joined)
	{
		if (part.empty() || part == "_" || part == "." || name_is_space(part[0])) continue;
		tokens.emplace_back(std::move(part));
	}

	return tokens;
}

// The words from begin to end joined by spaces, leaving out anything in square brackets: [GROUP] is a tag. Round
// brackets keep what they hold, tight against it: The Office (US).
static std::string name_build(const std::vector<std::string>& tokens, const size_t begin, const size_t end)
{
	std::string result;
	auto brackets = false;

	for (auto i = begin; i < end && i < tokens.size(); ++i)
	{
		const auto& t = tokens[i];

		if (t == "[")
		{
			brackets = true;
		}
		else if (brackets)
		{
			brackets = t != "]";
		}
		else if (t == ")")
		{
			result += t;
		}
		else
		{
			if (!result.empty() && result.back() != '(') result += ' ';
			result += t;
		}
	}

	return result;
}

media_name_props scan_info_from_title(const std::string_view name8)
{
	media_name_props result;

	const auto name = std::string_view(std::bit_cast<const char*>(name8.data()), name8.size());
	const auto tokens = name_tokens(name);
	const auto n = tokens.size();

	const auto is_hard = [&tokens](const size_t i)
	{
		return name_hard_tags().contains(tokens[i]) || name_is_dimensions(tokens[i]);
	};

	// The release group ends a scene name after a hyphen: "-E5150" is a group, not episode 5150.
	const auto is_group = [&tokens, n](const size_t i)
	{
		const std::string_view t = tokens[i];
		return i + 1 == n && i > 0 && tokens[i - 1] == "-" && t.size() > 1 && name_lower(t[0]) == 'e' &&
		       name_all_digits(t.substr(1));
	};

	auto first_year = n;
	auto found = n;

	for (size_t i = 0; i < n; ++i)
	{
		if (!result.is_release && (is_hard(i) || name_strong_tags().contains(tokens[i]))) result.is_release = true;
		if (first_year == n && name_is_year(tokens[i])) first_year = i;
		if (found == n && name_parse_episode(tokens[i]) && !is_group(i)) found = i;
	}

	const auto marker = std::min(found, first_year);

	const auto is_stop = [&](const size_t i)
	{
		return is_hard(i) || (result.is_release && i > marker && name_soft_tags().contains(tokens[i]));
	};

	const auto first_stop = [&](const size_t from)
	{
		for (auto i = from; i < n; ++i)
		{
			if (is_stop(i)) return i;
		}

		return n;
	};

	if (found == n)
	{
		// Show.2024.01.07, as sports and daily shows are named, or Show.2023-11-09 as German broadcasters write
		// it. Only a release name - one with tags after the date - is a dated episode: "Four men 1906-03-28" is
		// a personal name with a date in it.
		const auto stop = first_stop(0);
		const auto limit = stop < n ? std::min(n < 2 ? 0 : n - 2, stop) : 0;

		for (size_t i = 1; i < limit; ++i)
		{
			if (!name_is_year(tokens[i])) continue;

			const size_t step = i + 4 < n && tokens[i + 1] == "-" && tokens[i + 3] == "-" ? 2 : 1;
			const std::string_view month = tokens[i + step];
			const std::string_view day = i + 2 * step < n ? std::string_view(tokens[i + 2 * step]) : std::string_view{};

			if (name_is_month(month) && name_is_day(day))
			{
				const auto title_begin = i + 2 * step + 1;
				result.show = name_build(tokens, 0, i);
				result.title = name_build(tokens, title_begin, first_stop(title_begin));
				result.year = name_to_int(tokens[i]);
				result.aired_month = name_to_int(month);
				result.aired_day = name_to_int(day);
				result.has_episode = true;
				scan_trim(result.title);
				scan_trim(result.show);
				return result;
			}
		}

		// In a release name a film's title is everything before its release year: the last year ahead of the
		// first resolution, codec or disc source. Title words that are also tags (Madame.Web) stay in the title.
		size_t anchor = 0;

		for (size_t i = 1; i < n; ++i)
		{
			if (name_strong_tags().contains(tokens[i]))
			{
				anchor = i;
				break;
			}
		}

		for (auto j = anchor; j-- > 1;)
		{
			if (!name_is_year(tokens[j])) continue;

			auto title_end = j;
			while (title_end > 0 && name_is_pre_title_stop(tokens[title_end - 1])) --title_end;

			result.year = name_to_int(tokens[j]);
			result.title = name_build(tokens, 0, title_end);
			scan_trim(result.title);
			return result;
		}
	}

	auto end_show = found;

	while (end_show != 0 && end_show != n && tokens[end_show - 1] == "-")
	{
		--end_show;
	}

	if (end_show >= 3 && end_show != n && tokens[end_show - 1] == ")" && name_is_year(tokens[end_show - 2]) &&
	    tokens[end_show - 3] == "(")
	{
		// Show (2023) - S01E05: the year belongs to the show. Brackets holding anything else are part of its name,
		// as The Office (US) is another show from The Office (UK).
		result.year = name_to_int(tokens[end_show - 2]);
		end_show -= 3;
	}
	else if (end_show > 1 && end_show != n && name_is_year(tokens[end_show - 1]))
	{
		// Found.2023.S01E05: the year belongs to the show, as (2023) would.
		result.year = name_to_int(tokens[end_show - 1]);
		--end_show;
	}

	auto end_title = first_stop(0);

	while (end_title != 0 && end_title != n && name_is_pre_title_stop(tokens[end_title - 1]))
	{
		--end_title;
	}

	name_episode leading;

	// A file holding several episodes numbers the rest of its range after the first - S01E01-E02, S01E01-02,
	// Sonarr's S01E01 - S01E02 - and those belong to the marker, not the title. A bare number counts only close
	// above the first, so a title that starts with a number keeps it: S01E05 - 22 Minutes.
	const auto past_range = [&tokens, n](size_t i, const int first_episode)
	{
		while (i + 1 < n && tokens[i] == "-")
		{
			const std::string_view next = tokens[i + 1];
			name_episode e;
			const auto marker = name_match_sxxeyy(next, e) || name_match_bare_episode(next, e);
			const auto number = !marker && next.size() <= 3 && name_all_digits(next) &&
			                    name_to_int(next) > first_episode && name_to_int(next) <= first_episode + 5;
			if (!marker && !number) break;
			i += 2;
		}

		return i;
	};

	if (found != n && found != 0)
	{
		const auto episode = *name_parse_episode(tokens[found]);
		result.show = name_build(tokens, 0, end_show);
		result.season = episode.season;
		result.episode = episode.episode;
		result.episode_of = episode.episode_of;
		result.has_episode = true;
		result.title = name_build(tokens, past_range(found + 1, episode.episode), end_title);
	}
	else if (found == 0 && n != 0 && name_match_sxxeyy(tokens[0], leading))
	{
		// S01E05.Pilot: an episode whose show only its folders name.
		result.season = leading.season;
		result.episode = leading.episode;
		result.has_episode = true;
		result.title = name_build(tokens, past_range(1, leading.episode), end_title);
	}
	else
	{
		auto movie_title_end = end_title;
		auto found_year = false;

		if (movie_title_end != 0 && name_is_year(tokens[movie_title_end - 1]))
		{
			result.year = name_to_int(tokens[movie_title_end - 1]);
			--movie_title_end;
			found_year = true;
		}
		else if (movie_title_end >= 3 && tokens[movie_title_end - 1] == ")" &&
		         name_is_year(tokens[movie_title_end - 2]) && tokens[movie_title_end - 3] == "(")
		{
			result.year = name_to_int(tokens[movie_title_end - 2]);
			movie_title_end -= 3;
			found_year = true;
		}
		else if (end_title != n)
		{
			// Movie.2023.GERMAN.1080p: in a name with a release tag the year is the last one ahead of it, past any
			// language or edition tags. A personal name with no release tag keeps its plain reading.
			for (auto j = movie_title_end; j-- > 1;)
			{
				if (name_is_year(tokens[j]))
				{
					result.year = name_to_int(tokens[j]);
					movie_title_end = j;
					found_year = true;
					break;
				}
			}
		}

		if ((end_title != n || found_year) && movie_title_end != 0)
		{
			result.title = name_build(tokens, 0, movie_title_end);
		}
	}

	scan_trim(result.title);
	scan_trim(result.show);

	return result;
}

// What a folder says of the show inside it: "Breaking Bad (2008)", a season pack such as "Show.Name.S01.1080p",
// or a season folder - "Season 2", "Specials" - that leaves the show to the folder above.
struct folder_show_reading
{
	std::string show;
	int season = 0;
	int year = 0;
	bool is_season_folder = false;
};

static folder_show_reading read_show_folder(const std::string_view folder8)
{
	static const name_word_set season_words{"season",    "series",   "staffel", "saison",
	                                        "temporada", "stagione", "seizoen"};
	static const name_word_set special_words{"specials", "special", "extras"};

	folder_show_reading result;
	const auto folder = std::string_view(std::bit_cast<const char*>(folder8.data()), folder8.size());

	// A drive or share root names no show: C:\, \\server\video.
	if (folder.find_first_of("\\/:") != std::string_view::npos) return result;

	std::vector<std::string_view> words;
	size_t start = 0;

	for (size_t i = 0; i <= folder.size(); ++i)
	{
		if (i == folder.size() || name_is_space(folder[i]) || folder[i] == '.' || folder[i] == '_')
		{
			if (i > start) words.emplace_back(folder.substr(start, i - start));
			start = i + 1;
		}
	}

	if (words.size() == 1 && special_words.contains(words[0]))
	{
		result.is_season_folder = true;
		return result;
	}

	auto show_end = words.size();

	for (size_t i = 0; i < words.size(); ++i)
	{
		const auto w = words[i];

		if (season_words.contains(w) && i + 1 < words.size() && name_all_digits(words[i + 1]) &&
		    words[i + 1].size() <= 4)
		{
			result.season = name_to_int(words[i + 1]);
			result.is_season_folder = true;
			show_end = i;
			break;
		}

		if (w.size() >= 2 && w.size() <= 5 && name_lower(w[0]) == 's' && name_all_digits(w.substr(1)))
		{
			result.season = name_to_int(w.substr(1));
			result.is_season_folder = true;
			show_end = i;
			break;
		}
	}

	std::string show_text;

	for (size_t i = 0; i < show_end; ++i)
	{
		if (!show_text.empty()) show_text += ' ';
		show_text += words[i];
	}

	if (!show_text.empty())
	{
		auto parsed = scan_info_from_title(show_text);

		if (!parsed.title.empty() && !parsed.has_episode)
		{
			result.show = std::move(parsed.title);
			result.year = parsed.year;
		}
		else
		{
			result.show = std::move(show_text);
		}

		scan_trim(result.show);
	}

	return result;
}

media_name_props scan_info_from_path(const std::string_view name, const std::string_view folder,
                                     const std::string_view parent_folder)
{
	auto result = scan_info_from_title(name);
	if (result.aired_month != 0) return result;

	const auto here = read_show_folder(folder);

	if (!result.has_episode && here.is_season_folder)
	{
		// E05.Title or 1x05 in a season folder: a name that numbers only its episode. Out of one, E30 is as
		// likely a car as an episode, so only a season folder makes it one.
		const auto tokens = name_tokens(std::string_view(std::bit_cast<const char*>(name.data()), name.size()));
		name_episode leading;

		if (!tokens.empty() && (name_match_bare_episode(tokens[0], leading) || name_match_season_x(tokens[0], leading)))
		{
			auto title_end = size_t{1};
			while (title_end < tokens.size() && !name_hard_tags().contains(tokens[title_end]) &&
			       !name_is_dimensions(tokens[title_end]))
				++title_end;

			result = {};
			result.season = leading.season;
			result.episode = leading.episode;
			result.has_episode = true;
			result.title = name_build(tokens, 1, title_end);
			scan_trim(result.title);
		}
	}

	if (!result.has_episode) return result;

	// E05 in "Show/Season 2" names its episode but not its season; S01E05 names both.
	const auto needs_show = result.show.empty();
	const auto needs_season = result.season == 0 && result.episode_of == 0;
	if (!needs_show && !needs_season) return result;

	auto show = here.show;
	auto year = here.year;

	if (show.empty() && here.is_season_folder)
	{
		const auto above = read_show_folder(parent_folder);
		show = above.show;
		year = above.year;
	}

	if (needs_show && !show.empty())
	{
		result.show = std::move(show);
		if (result.year == 0) result.year = year;
	}

	if (needs_season && here.season != 0)
	{
		result.season = here.season;
	}

	return result;
}

// A domain such as MkvCage.com or MVGroup.org, which a release group writes into a container's title.
static bool text_has_domain(const std::string_view text)
{
	static const name_word_set domains{"com", "net", "org", "info", "biz",  "xyz",    "to",   "cc", "tv",
	                                   "ws",  "ru",  "me",  "io",   "club", "online", "site", "top"};

	if (core::contains(text, "www.")) return true;

	for (size_t i = 1; i < text.size(); ++i)
	{
		if (text[i] != '.' || !(name_is_letter(text[i - 1]) || name_is_digit(text[i - 1]))) continue;

		auto end = i + 1;
		while (end < text.size() && name_is_letter(text[end])) ++end;

		const auto after_ok = end == text.size() || !(name_is_letter(text[end]) || name_is_digit(text[end]));
		if (end > i + 1 && after_ok && domains.contains(text.substr(i + 1, end - i - 1))) return true;
	}

	return false;
}

// Text in a container's title or comment that is no title at all: a release name, a website, or the file's own
// name. 58 of the 64 container titles in one collection of films were these, and each displaced a good name.
static bool is_release_text(const std::string_view text8, const std::string_view file_name8, const bool is_title)
{
	if (text8.empty()) return false;

	const auto text = std::string_view(std::bit_cast<const char*>(text8.data()), text8.size());
	const auto file_name = std::string_view(std::bit_cast<const char*>(file_name8.data()), file_name8.size());

	if (core::icmp(core::trim(text8), file_name8) == 0) return true;
	if (text_has_domain(text)) return true;

	const auto tokens = name_tokens(text);
	const auto is_release_tag = [](const std::string_view t)
	{
		// uhd and 4k name nature films as often as they name a release.
		return (name_strong_tags().contains(t) && core::icmp(t, "uhd") != 0 && core::icmp(t, "4k") != 0) ||
		       name_is_dimensions(t);
	};

	if (std::ranges::any_of(tokens, is_release_tag)) return true;
	if (!is_title) return false;

	name_episode e;
	if (std::ranges::any_of(tokens, [&e](const std::string& t)
	{ return name_match_sxxeyy(t, e) || name_match_season_x(t, e) || name_match_part_of(t, e); }))
		return true;

	// Star.Wars.Rebels.4x05.The.Occupation: words joined by dots with no space is a scene name. S.W.A.T. is not.
	if (text.find(' ') == std::string_view::npos)
	{
		auto words = 0;
		auto long_words = 0;

		for (const auto part : core::split(text, false, [](const char c) { return c == '.'; }))
		{
			++words;
			if (part.size() > 1) ++long_words;
		}

		if (words >= 3 && long_words >= 2) return true;
	}

	// "Equilibrium - YIFY": a title signed by the group the file name ends with.
	if (const auto dash = text.rfind(" - "); dash != std::string_view::npos)
	{
		const auto group = core::trim(text8.substr(dash + 3));

		if (group.size() > 1 && group.find(' ') == std::string_view::npos)
		{
			const auto name_tokens_list = name_tokens(file_name);
			const auto first_tag = std::ranges::find_if(name_tokens_list, [](const std::string& t)
			{ return name_hard_tags().contains(t) || name_strong_tags().contains(t) || name_is_dimensions(t); });

			if (std::any_of(first_tag, name_tokens_list.end(),
			                [group](const std::string& t) { return core::icmp(t, group) == 0; }))
				return true;
		}
	}

	return false;
}

void derive_name_values(prop::item_metadata& md, const std::string_view name, const std::string_view folder,
                        const std::string_view parent_folder, const prop::library_kind library)
{
	// What an earlier derivation filled goes first, so every load answers from the current reading of names.
	if (md.from_name & prop::from_name::show) md.show = {};
	if (md.from_name & prop::from_name::title) md.title = {};
	if (md.from_name & prop::from_name::year) md.year = 0;
	if (md.from_name & prop::from_name::season) md.season = 0;
	if (md.from_name & prop::from_name::episode) md.episode = {0, 0};
	if (md.dates.has_source(prop::date_source::file_name)) md.dates = md.dates.without(prop::date_source::file_name);
	md.from_name = 0;
	md.kind = prop::media_kind::none;
	md.is_special = false;

	const auto props = scan_info_from_path(name, folder, parent_folder);

	// A title that repeats the file's name gives way to what the name says. A plain name says no title of its own,
	// so the title repeating it - Birthday party.mp4's "Birthday party" - is the only one there is, and stays.
	const auto title_is_name = !is_empty(md.title) && core::icmp(core::trim(md.title.sv()), name) == 0;
	const auto name_says_more = !props.title.empty() || props.has_episode || props.is_release;
	if (title_is_name ? name_says_more : is_release_text(md.title.sv(), name, true)) md.title = {};
	if (is_release_text(md.comment.sv(), name, false)) md.comment = {};

	if (is_empty(md.show) && !props.show.empty())
	{
		md.show = core::cache(props.show);
		md.from_name |= prop::from_name::show;
	}

	if (is_empty(md.title) && !props.title.empty())
	{
		md.title = core::cache(props.title);
		md.from_name |= prop::from_name::title;
	}

	if (md.year == 0 && props.year != 0)
	{
		md.year = static_cast<uint16_t>(props.year);
		md.from_name |= prop::from_name::year;
	}

	if (md.season == 0 && props.season != 0)
	{
		md.season = static_cast<uint16_t>(props.season);
		md.from_name |= prop::from_name::season;
	}

	if (props.has_episode && prop::is_null(md.episode))
	{
		if (props.episode != 0)
		{
			md.episode = prop::number_pair(props.episode, props.episode_of);
			md.from_name |= prop::from_name::episode;
		}
		else if (props.aired_month == 0)
		{
			md.is_special = true;
		}
	}

	if (library == prop::library_kind::personal || library == prop::library_kind::music) return;

	const auto is_episode = props.has_episode || (!is_empty(md.show) && !prop::is_null(md.episode));
	// A media manager's .nfo dates what it describes, so that date marks a film it described, whatever the name.
	const auto is_film = !is_episode &&
	                     (library == prop::library_kind::films_tv || (props.is_release && md.year != 0) ||
	                      md.dates.has_source(prop::date_source::media_manager));

	if (is_episode)
	{
		md.kind = prop::media_kind::episode;

		if (props.aired_month != 0)
		{
			const core::date_t aired(props.year, props.aired_month, props.aired_day, 0, 0, 0);
			const auto best = md.dates.best();

			if (aired.is_valid() && (!best.is_valid() || best.to_days() != aired.to_days()))
				md.dates.add(prop::date_source::file_name, aired);
		}
	}
	else if (is_film)
	{
		md.kind = prop::media_kind::film;

		// A download files under the year it was released, not the day it was copied; a file whose own dates
		// already name that year keeps them.
		if (md.year > 1800 && md.year < 2100)
		{
			const auto best = md.dates.best();
			if (!best.is_valid() || best.year() != md.year)
				md.dates.add(prop::date_source::file_name, core::date_t(md.year, 1, 1, 0, 0, 0));
		}
	}
}

index_state::item_scan_request index_state::make_scan_request(const df::item_element_ptr& item,
                                                              const bool load_thumbnail, const bool claim_loading)
{
	core::assert_true(platform::is_ui_thread());
	const auto is_folder = item->is_folder();
	const auto thumbnail_needed = load_thumbnail && !is_folder && item->should_load_thumbnail();
	const auto thumbnail_generation = thumbnail_needed && claim_loading ? item->begin_thumbnail_load() : 0;
	return {item,
	        item->path(),
	        item->folder(),
	        item->file_type(),
	        is_folder,
	        load_thumbnail && !is_folder,
	        thumbnail_needed,
	        item->has_thumb(),
	        thumbnail_generation};
}

index_state::item_scan_requests index_state::make_scan_requests(const df::item_set& items, const bool load_thumbnails)
{
	core::assert_true(platform::is_ui_thread());
	item_scan_requests requests;
	requests.reserve(items.size());

	for (const auto& item : items.items())
	{
		requests.emplace_back(make_scan_request(item, load_thumbnails));
	}

	return requests;
}

bool index_state::scan_items(const df::item_set& items_to_scan, const bool load_thumbs,
                             const bool refresh_from_file_system, const bool only_if_needed, const bool scan_if_offline,
                             const core::cancel_token& token, const bool force)
{
	return scan_items(make_scan_requests(items_to_scan, load_thumbs), refresh_from_file_system, only_if_needed,
	                  scan_if_offline, token, force);
}

bool index_state::scan_items(const item_scan_requests& requests, const bool refresh_from_file_system,
                             const bool only_if_needed, const bool scan_if_offline, const core::cancel_token& token,
                             const bool force)
{
	auto metadata_refresh_needed = false;
	std::vector<std::pair<std::weak_ptr<df::item_element>, core::file_path>> updated_items;
	updated_items.reserve(requests.size());
	{
		core::measure_ms ms(stats.scan_items_ms);
		core::scope_locked_inc l(scanning_items);
		const auto permit = _faces->scan_io().start_index();
		if (!permit) return false;
		core::folder_groups items_by_folder;
		items_by_folder.build(requests, [](const item_scan_request& r) { return r.folder; },
		                      [](const item_scan_request& r) { return !r.is_folder; });

		const auto now = core::utc_now();
		db_write_batch writes(*this);

		for (const auto& ff : items_by_folder.groups())
		{
			if (token.is_cancelled()) break;

			const auto node = validate_folder(ff.folder, refresh_from_file_system, now);
			if (!node.folder) continue;

			// The refresh is what learns the time a write patched in place gave its file.
			if (refresh_from_file_system && _has_face_restamps.load())
			{
				std::vector<core::file_path> paths;
				for (const auto request_index : items_by_folder.elements(ff))
					paths.emplace_back(requests[request_index].path);
				spend_face_restamps(node.folder, paths);
			}

			for (const auto request_index : items_by_folder.elements(ff))
			{
				const auto& request = requests[request_index];

				if (token.is_cancelled()) break;

				if (!only_if_needed || request.thumbnail_needed)
				{
					const auto found_file = find_file(node.folder->files, request.path.name());
					const auto is_new = found_file == node.folder->files.end();
					// Thumbnail generation on its own is not a metadata refresh, so it must not force a regroup.
					const auto metadata_scan_wanted = is_new || force ||
					                                  needs_scan_impl(node.folder, *found_file, false, scan_if_offline);
					const auto scan_possible = metadata_scan_wanted || request.thumbnail_needed;
					const auto scanned_before = is_new ? core::date_t{} : found_file->metadata_scanned.load();

					scan_item(node.folder, request.path, request.load_thumbnail, request.thumbnail_needed,
					          request.had_thumbnail, scan_if_offline, request.lifetime, true, request.file_type, force,
					          false, false, &writes, request.thumbnail_generation);

					if (metadata_scan_wanted)
					{
						// A file that cannot be scanned never advances metadata_scanned, so it reports
						// needs_scan on every pass - summarise on effect, not on intent.
						const auto found_after = find_file(node.folder->files, request.path.name());
						metadata_refresh_needed |= found_after != node.folder->files.end() &&
						                           !(found_after->metadata_scanned.load() == scanned_before);
					}

					// Items already carry the index record the query materialised them from, so a republish
					// is only worth a UI hop when a scan could run or validate_folder refreshed the folder.
					if (scan_possible || node.was_updated)
					{
						updated_items.emplace_back(request.lifetime, request.path);
					}
				}
			}

			// Per folder, so a long batch neither holds the rows nor loses more than one folder's work.
			writes.flush();
		}

		struct folder_update
		{
			std::weak_ptr<df::item_element> lifetime;
			core::folder_path folder;
			df::index_folder_item_ptr info;
			core::count_and_size total;
		};

		std::vector<folder_update> folder_updates;

		for (const auto& request : requests)
		{
			if (token.is_cancelled()) break;

			if (request.is_folder)
			{
				const auto folder_path = request.folder;
				const auto node = validate_folder(folder_path, refresh_from_file_system, now);
				// A folder that cannot be enumerated and was never indexed answers null, and
				// update_folder dereferences whatever record it is handed.
				if (!node.folder) continue;
				// Re-summarising a folder is not a metadata refresh. Reporting one unconditionally made
				// every scan of a listing that contains a folder re-invalidate index_summary (and
				// group_layout via queue_scan_displayed_items), which never settled.
				metadata_refresh_needed |= node.was_updated;
				folder_updates.emplace_back(request.lifetime, folder_path, node.folder,
				                            platform::calc_folder_summary(folder_path, setting.show_hidden, token));
			}
		}

		// One publication for the whole batch rather than a UI hop per folder.
		if (!folder_updates.empty())
		{
			_async.queue_ui([folder_updates = std::move(folder_updates)]
			{
				for (const auto& update : folder_updates)
				{
					const auto item = update.lifetime.lock();
					if (item && item->is_folder() && item->folder() == update.folder)
					{
						item->update_folder(update.info, update.total);
					}
				}
			});
		}
	}

	struct completed_thumbnail
	{
		std::weak_ptr<df::item_element> item;
		core::file_path path;
		uint64_t generation = 0;
	};

	std::vector<completed_thumbnail> completed;
	completed.reserve(requests.size());
	for (const auto& request : requests)
	{
		if (request.thumbnail_needed)
			completed.emplace_back(request.lifetime, request.path, request.thumbnail_generation);
	}

	if (!completed.empty() || !updated_items.empty())
	{
		_async.queue_ui([this, completed = std::move(completed), updated_items = std::move(updated_items), token]
		{
			for (const auto& completion : completed)
			{
				const auto current_item = completion.item.lock();
				if (current_item && current_item->path() == completion.path &&
				    current_item->is_current_thumbnail_load(completion.generation))
				{
					current_item->is_loading_thumbnail(false);
					// Staging must run even when the batch was cancelled: this path publishes with
					// stage_surface false, so anything loaded before the cancel would stay unstaged and
					// the item would never ask for its thumbnail again.
					current_item->stage_thumbnail_surface(_async);
				}
				else
				{
					core::bump(df::thumbnail_perf.scan_completions_stale);
				}
			}

			auto layout_changed = false;

			for (const auto& [item, path] : updated_items)
			{
				const auto current_item = item.lock();
				if (!current_item || current_item->path() != path) continue;

				const auto current_info = find_item(path);
				if (current_info.name == path.name()) layout_changed |= current_item->update(path, current_info);
			}

			// A republished item can change its tile geometry - a newly scanned size, or cover art the
			// tile is now shaped by - and nothing else in this hop asks for the layout it needs.
			if (layout_changed) _async.invalidate_view(view_invalid::view_layout | view_invalid::view_redraw);
		});
	}

	const auto load_thumbs = std::ranges::any_of(requests, [](const auto& request) { return request.load_thumbnail; });
	core::trace(std::format("Index scan {} items (thumbs={} refresh-fs={}) in {} ms", requests.size(), load_thumbs,
	                        refresh_from_file_system, stats.scan_items_ms));
	if (metadata_refresh_needed)
	{
		_async.invalidate_view(view_invalid::index_summary);
	}
	return metadata_refresh_needed;
}

void index_state::scan_folder(const folder_path folder_path, const df::index_folder_item_ptr& folder)
{
	for (const auto& f : folder->files)
	{
		scan_item(folder, {folder_path, f.name}, false, false, false, false, {}, false, f.ft);
	}

	// See the comment at the other folders_snapshot() call sites: the returned shared_ptr must
	// outlive the loop, not just the range-for initializer.
	const auto folders_snapshot = folder->folders_snapshot();

	for (const auto& f : *folders_snapshot)
	{
		queue_scan_folder(folder_path.combine(f->name));
	}
}

bool index_state::scan_folder(const folder_path folder_path, const bool mark_is_indexed, const core::date_t timestamp)
{
	core::scope_locked_inc l(scanning_items);
	const auto permit = _faces->scan_io().start_index();
	if (!permit) return false;
	const auto node = validate_folder(folder_path, true, timestamp);

	if (node.deferred)
	{
		// The node may not list what is on disk - folders just copied in, for one - and the walk below
		// would never reach them. The follow-up rescans the whole folder instead.
		queue_deferred_validation(folder_path, true);
		return false;
	}

	if (!node.folder) return false;
	node.folder->is_in_collection = mark_is_indexed;
	scan_folder(folder_path, node.folder);

	if (node.folder->is_in_collection && node.was_updated)
	{
		_async.invalidate_view(view_invalid::index_summary);
	}

	return node.was_updated;
}

void index_state::queue_scan_listed_items(const df::item_set& listed_items)
{
	static std::atomic_int version;
	core::cancel_token token(version);
	auto requests = make_scan_requests(listed_items, false);

	_async.queue_async(async_queue::scan_folder, [this, requests = std::move(requests), token]
	{
		// Presence matching walks every file in every indexed folder for every listed item, so it is only
		// worth doing when this scan actually moved an index record.
		if (scan_items(requests, false, false, false, token))
		{
			_async.invalidate_view(view_invalid::presence);
		}
	});
}

void index_state::claim_for_write(const std::vector<core::file_path>& paths)
{
	core::assert_true(platform::is_ui_thread());

	for (const auto& path : paths)
	{
		++_write_claims[path];
	}
}

void index_state::release_write_claim(const std::vector<core::file_path>& paths)
{
	core::assert_true(platform::is_ui_thread());

	for (const auto& path : paths)
	{
		const auto found = _write_claims.find(path);
		if (found == _write_claims.end()) continue;
		if (--found->second <= 0) _write_claims.erase(found);
	}

	if (_deferred_modified_scans.empty()) return;

	df::item_set still_claimed;
	df::item_set ready;

	for (const auto& i : _deferred_modified_scans.items())
	{
		if (_write_claims.contains(i->path())) still_claimed.add(i);
		else ready.add(i);
	}

	_deferred_modified_scans = std::move(still_claimed);

	// Deferred because a write was running, so the index record is stale by construction.
	if (!ready.empty()) queue_scan_modified_items(std::move(ready), true);
}

void index_state::queue_scan_modified_items(df::item_set items_to_scan, const bool force)
{
	core::assert_true(platform::is_ui_thread());

	if (!_write_claims.empty())
	{
		df::item_set unclaimed;

		for (const auto& i : items_to_scan.items())
		{
			if (_write_claims.contains(i->path())) _deferred_modified_scans.add(i);
			else unclaimed.add(i);
		}

		if (unclaimed.empty()) return;
		items_to_scan = std::move(unclaimed);
	}

	auto requests = make_scan_requests(items_to_scan, true);
	_async.queue_async(async_queue::scan_modified_items, [this, requests = std::move(requests), force]
	{
		const auto start_ms = core::now_ms();
		scan_items(requests, true, false, false, {}, force);
		_async.invalidate_view(view_invalid::index_summary | view_invalid::media_elements | view_invalid::presence);
		core::trace(std::format("Index scan modified {} items in {} ms", requests.size(), core::now_ms() - start_ms));
	});
}

// Reads waiting on the decode threads, at most: two for each keeps every decoder busy while the thumbnailing
// thread reads the next file, without reading so far ahead that scrolling makes the reads wasted.
static uint32_t max_visible_decodes()
{
	return static_cast<uint32_t>(index_state::thumbnail_decode_threads()) * 2;
}

// And at most this many bytes of them, however few - though one read is always let through, however large.
static constexpr uint64_t max_visible_decode_bytes = 256ull * 1024 * 1024;

int index_state::thumbnail_decode_threads()
{
	// A quarter of the cores, between one and four, leaves the rest to the interface, the thumbnailing thread
	// and everything else that decodes.
	static const auto threads = std::clamp(static_cast<int>(std::thread::hardware_concurrency()) / 4, 1, 4);
	return threads;
}

void index_state::load_visible_thumbnails(const void* const owner, const df::item_elements& ordered)
{
	core::assert_true(platform::is_ui_thread());

	database::thumbnail_requests db_requests;
	df::item_elements offline;

	for (const auto& item : ordered)
	{
		if (const auto generation = item->begin_db_thumbnail_query())
		{
			item->db_thumbnail_query_in_flight(true);
			db_requests.emplace_back(database::make_thumbnail_request(item, generation));
		}
		else
		{
			item->add_if_shell_thumbnail_needed(offline);
		}
	}

	// Those the database has yet to answer are held back here; its answer adds them.
	plan_visible_thumbnails(owner, ordered);

	if (!offline.empty()) queue_scan_offline_thumbnails(std::move(offline));
	if (db_requests.empty()) return;

	_async.queue_database([this, requests = std::move(db_requests)](const database& db) mutable
	{
		// Publishes an answer for every file, which releases each one held back for it.
		db.load_thumbnails(*this, requests);

		_async.queue_ui([this, requests = std::move(requests)]
		{
			df::item_elements answered;
			answered.reserve(requests.size());

			for (const auto& request : requests)
			{
				auto item = request.lifetime.lock();
				if (item && item->path() == request.path && item->is_visible()) answered.emplace_back(std::move(item));
			}

			queue_stage_thumbnails(answered);

			// What the database lacked can now be planned. The plan is made again in its owner's latest order
			// rather than added to, so an answered item on screen goes ahead of what it held off screen.
			if (_visible_plan_owner) replan_visible_thumbnails();

			df::item_elements offline_answered;
			for (const auto& item : answered) item->add_if_shell_thumbnail_needed(offline_answered);
			if (!offline_answered.empty()) queue_scan_offline_thumbnails(std::move(offline_answered));
		});
	});
}

void index_state::plan_visible_thumbnails(const void* const owner, const df::item_elements& ordered)
{
	core::assert_true(platform::is_ui_thread());

	_visible_plan_owner = owner;
	_visible_plan_order = ordered;
	replan_visible_thumbnails();
}

// What a replacement hands back without asking for it again is what scrolling dropped.
static void count_dropped_thumbnail_requests(const std::deque<index_state::item_scan_request>& unreached)
{
	size_t dropped = 0;

	for (const auto& request : unreached)
	{
		const auto item = request.lifetime.lock();
		if (!item || !item->is_loading_thumbnail()) ++dropped;
	}

	core::bump(df::thumbnail_perf.plan_dropped, dropped);
}

void index_state::replan_visible_thumbnails()
{
	core::bump(df::thumbnail_perf.plans);
	const auto unreached = release_visible_plan();
	extend_visible_thumbnails(_visible_plan_order);
	count_dropped_thumbnail_requests(unreached);
}

void index_state::clear_visible_thumbnails(const void* const owner)
{
	core::assert_true(platform::is_ui_thread());
	if (owner != _visible_plan_owner) return;

	_visible_plan_owner = nullptr;
	_visible_plan_order.clear();
	count_dropped_thumbnail_requests(release_visible_plan());
}

std::deque<index_state::item_scan_request> index_state::release_visible_plan()
{
	std::deque<item_scan_request> unreached;
	auto regroup = false;

	{
		core::exclusive_lock lock(_visible_plan.mutex);
		std::swap(unreached, _visible_plan.pending);

		// With nothing taken left to complete, no completion will make the regroup these were holding back.
		if (_visible_plan.regroup && _visible_plan.taken == 0)
		{
			_visible_plan.regroup = false;
			regroup = true;
		}
	}

	if (regroup) _async.invalidate_view(view_invalid::view_layout | view_invalid::group_layout);

	// The thumbnailing thread will never reach these, so their claims are handed back now rather than when it
	// would have: a newer plan may want them at once.
	for (const auto& request : unreached)
	{
		const auto item = request.lifetime.lock();

		if (item && item->path() == request.path && item->is_current_thumbnail_load(request.thumbnail_generation))
		{
			item->is_loading_thumbnail(false);
		}
	}

	return unreached;
}

void index_state::extend_visible_thumbnails(const df::item_elements& ordered)
{
	core::assert_true(platform::is_ui_thread());

	// Read here because the renderer owns it and changes it only on this thread.
	const auto handoff = render::yuv_textures_enabled ? surface_handoff::planar : surface_handoff::packed;
	item_scan_requests added;

	for (const auto& item : ordered)
	{
		// A file being written is left out; items_view::retry_visible_thumbnails asks again once the write has
		// released it.
		if (!_write_claims.empty() && _write_claims.contains(item->path())) continue;
		if (!item->should_load_thumbnail()) continue;

		auto request = make_scan_request(item, true);
		request.handoff = handoff;
		added.emplace_back(std::move(request));
	}

	if (added.empty()) return;

	core::bump(df::thumbnail_perf.plan_requests, added.size());
	auto queue_pump = false;

	{
		core::exclusive_lock lock(_visible_plan.mutex);
		for (auto& request : added) _visible_plan.pending.emplace_back(std::move(request));
		core::record_peak(df::thumbnail_perf.plan_peak, static_cast<uint32_t>(_visible_plan.pending.size()));
		queue_pump = !_visible_plan.pump_queued;
		_visible_plan.pump_queued = true;
	}

	if (queue_pump) _async.queue_async(async_queue::scan_displayed_items, [this] { pump_visible_thumbnails(); });
}

// The thumbnailing thread: takes the plan's requests from the front, one file at a time, so the order a view
// asked for is the order the files are read in.
void index_state::pump_visible_thumbnails()
{
	core::scope_locked_inc thumbnailing(thumbnailing_items);
	const auto max_decodes = max_visible_decodes();

	while (!platform::is_closing())
	{
		std::optional<item_scan_request> request;

		{
			core::exclusive_lock lock(_visible_plan.mutex);
			const auto decoders_full = _visible_plan.decodes >= max_decodes ||
			                           (_visible_plan.decodes > 0 &&
			                            _visible_plan.decode_bytes >= max_visible_decode_bytes);

			if (_visible_plan.pending.empty() || decoders_full)
			{
				// Stopped for the decoders: the decode that makes room queues the pump again.
				if (decoders_full && !_visible_plan.pending.empty()) core::bump(df::thumbnail_perf.reader_waits);
				_visible_plan.pump_queued = false;
				return;
			}

			request.emplace(std::move(_visible_plan.pending.front()));
			_visible_plan.pending.pop_front();
			++_visible_plan.taken;
		}

		try
		{
			scan_visible_thumbnail(*request);
		}
		catch (const std::exception& e)
		{
			// A request that was not handed to a decoder ends here, or its claim would outlive it.
			core::log(__FUNCTION__, e.what());
			complete_visible_thumbnail(*request, false, false);
		}
	}
}

void index_state::scan_visible_thumbnail(const item_scan_request& request)
{
	core::scope_locked_inc scanning(scanning_items);
	const auto node = validate_folder(request.folder, false, core::utc_now());

	if (!node.folder)
	{
		complete_visible_thumbnail(request, false, false);
		return;
	}

	const auto found = find_file(node.folder->files, request.path.name());

	if (found == node.folder->files.end())
	{
		complete_visible_thumbnail(request, false, true);
		return;
	}

	// Thumbnail generation on its own is not a metadata refresh, so it must not force a regroup.
	const auto metadata_scan_wanted = needs_scan_impl(node.folder, *found, false, false);
	const auto scanned_before = found->metadata_scanned.load();
	const auto thumbnail_version = found->file_modified.load();
	core::bump(df::thumbnail_perf.scan_thumbs_scanned);

	// A still is read here and decoded on another thread, so this one - which reads every source the plan asks
	// for - moves on to the next file while the last decodes. What reads as it decodes - video, audio, RAW,
	// a still too large to hold whole - and a cloud placeholder or a file known to crash are scanned here whole.
	if (!(found->flags && df::index_item_flags::is_offline) && !crash_files().is_known_crash_file(request.path))
	{
		// Shared because a queued task must be copyable and a blob is not; the one decode that runs takes it.
		const auto source = std::make_shared<core::blob>();
		// Taken before the read, as scan_item takes it: the scan describes the file as it was read, and an edit
		// landing before the decode must still read as newer than the scan.
		const auto read_at = core::utc_now();

		{
			const record_open_path record(crash_files(), request.path, "read thumbnail source");
			const core::perf_timer timer(df::thumbnail_perf.source_read_us, &df::thumbnail_perf.source_read_max_us);
			*source = files::read_thumbnail_source(request.path, request.file_type);
		}

		if (!source->empty())
		{
			const auto bytes = source->size();

			{
				core::exclusive_lock lock(_visible_plan.mutex);
				++_visible_plan.decodes;
				_visible_plan.decode_bytes += bytes;
				core::record_peak(df::thumbnail_perf.decode_backlog_peak, _visible_plan.decodes);
			}

			core::bump(df::thumbnail_perf.source_reads);
			core::bump(df::thumbnail_perf.source_bytes, bytes);

			try
			{
				_async.queue_async(async_queue::thumbnail_decode,
				                   [this, request, folder = node.folder, source, read_at, thumbnail_version,
				                    metadata_scan_wanted, scanned_before]
				{
					decode_visible_thumbnail(request, folder, std::move(*source), read_at, thumbnail_version,
					                         metadata_scan_wanted, scanned_before);
				});
			}
			catch (...)
			{
				release_visible_decode(bytes);
				throw;
			}

			return;
		}
	}

	scan_item(node.folder, request.path, request.load_thumbnail, request.thumbnail_needed, request.had_thumbnail, false,
	          request.lifetime, true, request.file_type, false, false, false, nullptr, request.thumbnail_generation);

	const auto found_after = find_file(node.folder->files, request.path.name());
	complete_visible_thumbnail(request,
	                           metadata_scan_wanted && found_after != node.folder->files.end() &&
	                               !(found_after->metadata_scanned.load() == scanned_before),
	                           true);
}

// A thumbnail_decode thread: the CPU half of a still's scan, from the bytes the thumbnailing thread read.
void index_state::decode_visible_thumbnail(const item_scan_request& request, const df::index_folder_item_ptr& folder,
                                           core::blob source, const core::date_t read_at,
                                           const core::date_t thumbnail_version, const bool metadata_scan_wanted,
                                           const core::date_t scanned_before)
{
	const auto bytes = source.size();
	const core::scope_exit release([this, bytes] { release_visible_decode(bytes); });
	core::scope_locked_inc thumbnailing(thumbnailing_items);
	auto metadata_refreshed = false;

	try
	{
		core::scope_locked_inc scanning(scanning_items);
		const core::perf_timer timer(df::thumbnail_perf.decode_us, &df::thumbnail_perf.decode_max_us);
		const record_open_path record(crash_files(), request.path, "decode thumbnail source");

		files ff;
		const auto sr = ff.scan_thumbnail_source(std::move(source), setting.thumbnail_max_dimension);
		apply_scan_result(folder, request.path, sr, read_at, thumbnail_version, request.load_thumbnail,
		                  request.thumbnail_needed, request.had_thumbnail, request.lifetime, true, false, false,
		                  nullptr, false, request.thumbnail_generation, request.handoff);

		const auto found_after = find_file(folder->files, request.path.name());
		metadata_refreshed = metadata_scan_wanted && found_after != folder->files.end() &&
		                     !(found_after->metadata_scanned.load() == scanned_before);
	}
	catch (const std::exception& e)
	{
		core::log(__FUNCTION__, e.what());
	}

	complete_visible_thumbnail(request, metadata_refreshed, true);
}

void index_state::release_visible_decode(const size_t bytes)
{
	auto queue_pump = false;

	{
		core::exclusive_lock lock(_visible_plan.mutex);
		--_visible_plan.decodes;
		_visible_plan.decode_bytes -= bytes;

		// The thumbnailing thread stops reading while the decoders are full; the room made here is what starts
		// it again.
		if (!_visible_plan.pump_queued && !_visible_plan.pending.empty())
		{
			_visible_plan.pump_queued = true;
			queue_pump = true;
		}
	}

	if (queue_pump) _async.queue_async(async_queue::scan_displayed_items, [this] { pump_visible_thumbnails(); });
}

// Every planned request that the thumbnailing thread takes ends here, once, whatever became of its scan.
void index_state::complete_visible_thumbnail(const item_scan_request& request, const bool metadata_refreshed,
                                             const bool republish)
{
	if (metadata_refreshed) _async.invalidate_view(view_invalid::index_summary);
	auto regroup = false;

	{
		core::exclusive_lock lock(_visible_plan.mutex);
		// Floored so that a request a throw completed twice cannot wrap the count and stop regroups for good.
		if (_visible_plan.taken > 0) --_visible_plan.taken;
		_visible_plan.regroup = _visible_plan.regroup || metadata_refreshed;

		if (_visible_plan.regroup && _visible_plan.taken == 0 && _visible_plan.pending.empty())
		{
			_visible_plan.regroup = false;
			regroup = true;
		}
	}

	_async.queue_ui([this, lifetime = request.lifetime, path = request.path, generation = request.thumbnail_generation,
	                 regroup, republish]
	{
		if (const auto item = lifetime.lock(); item && item->path() == path)
		{
			if (item->is_current_thumbnail_load(generation)) item->is_loading_thumbnail(false);
			else core::bump(df::thumbnail_perf.scan_completions_stale);

			// A republished item can change its tile geometry - a newly scanned size, or cover art the tile is
			// now shaped by - and nothing else in this hop asks for the layout it needs.
			if (republish)
			{
				const auto current_info = find_item(path);

				if (current_info.name == path.name() && item->update(path, current_info))
				{
					_async.invalidate_view(view_invalid::view_layout | view_invalid::view_redraw);
				}
			}
		}

		_async.invalidate_view(regroup ? view_invalid::view_layout | view_invalid::group_layout
		                               : view_invalid::view_redraw);
	});
}

void index_state::queue_stage_thumbnails(const df::item_elements& items)
{
	if (items.empty()) return;

	core::assert_true(platform::is_ui_thread());
	for (const auto& item : items)
	{
		item->stage_thumbnail_surface(_async, true);
	}
}

void index_state::publish_thumbnail(std::weak_ptr<df::item_element> item, core::file_path path,
                                    df::const_image_ptr thumbnail, df::const_image_ptr cover_art,
                                    const core::date_t timestamp, const uint64_t generation, const bool fade_in,
                                    const bool stage_surface, core::const_surface_ptr surface) const
{
	_async.queue_ui(
		[this, item = std::move(item), path, thumbnail = std::move(thumbnail), cover_art = std::move(cover_art),
	     timestamp, generation, fade_in, stage_surface, surface = std::move(surface)]() mutable
	{
		const auto current_item = item.lock();
		if (!current_item || current_item->path() != path) return;
		const auto owns_loading = generation != 0 && current_item->is_current_thumbnail_load(generation);
		const auto owns_pixels = generation == 0 || current_item->is_current_thumbnail_request(generation);
		if (owns_loading) current_item->is_loading_thumbnail(false);
		if (!owns_pixels) return;

		const auto previous_dims = current_item->layout_dims();
		const auto previous_orientation = current_item->layout_orientation();
		current_item->thumbnail(std::move(thumbnail), std::move(cover_art), timestamp, fade_in);
		if (surface && current_item->adopt_thumbnail_surface(std::move(surface)))
		{
			core::bump(df::thumbnail_perf.surfaces_adopted);
		}
		const auto geometry_changed = previous_dims != current_item->layout_dims() ||
		                              previous_orientation != current_item->layout_orientation();
		if (stage_surface)
		{
			current_item->stage_thumbnail_surface(_async, true);
		}
		else
		{
			_async.invalidate_view(view_invalid::view_redraw);
		}
		if (geometry_changed) _async.invalidate_view(view_invalid::view_layout);
	});
}

void index_state::publish_thumbnails(thumbnail_results results, const bool invalidate_group_layout) const
{
	if (results.empty() && !invalidate_group_layout) return;

	_async.queue_ui([this, results = std::move(results), invalidate_group_layout]() mutable
	{
		auto geometry_changed = false;
		core::bump(df::thumbnail_perf.published_db, results.size());

		for (auto& result : results)
		{
			const auto item = result.lifetime.lock();
			if (!item) continue;
			// Answered, whatever it found, so a scan held back for the answer may go ahead - even when the
			// item was renamed while the query was in flight, since nothing else would ever release it.
			item->db_thumbnail_query_in_flight(false);
			if (item->path() != result.path) continue;
			if (result.generation != 0 && !item->is_current_thumbnail_request(result.generation)) continue;

			const auto previous_dims = item->layout_dims();
			const auto previous_orientation = item->layout_orientation();
			item->thumbnail(std::move(result.thumbnail), std::move(result.cover_art), result.timestamp);
			geometry_changed = geometry_changed || previous_dims != item->layout_dims() ||
			                   previous_orientation != item->layout_orientation();
		}

		_async.invalidate_view(invalidate_group_layout || geometry_changed
		                           ? view_invalid::view_redraw | view_invalid::view_layout
		                           : view_invalid::view_redraw);
	});
}

void index_state::publish_item_update(std::weak_ptr<df::item_element> item, core::file_path path) const
{
	_async.queue_ui([this, item = std::move(item), path]
	{
		const auto current_item = item.lock();
		if (!current_item || current_item->path() != path) return;

		const auto current_info = find_item(path);
		if (current_info.name != path.name()) return;

		if (current_item->update(path, current_info))
		{
			_async.invalidate_view(view_invalid::view_layout | view_invalid::view_redraw);
		}
	});
}

void index_state::publish_thumbnail_failure(std::weak_ptr<df::item_element> item, core::file_path path,
                                            const uint64_t generation) const
{
	_async.queue_ui([item = std::move(item), path, generation]
	{
		const auto current_item = item.lock();
		if (!current_item || current_item->path() != path) return;
		if (generation != 0 && !current_item->is_current_thumbnail_request(generation)) return;

		core::bump(df::thumbnail_perf.load_failures);
		current_item->failed_loading_thumbnail(true);
	});
}

void index_state::publish_crc(std::weak_ptr<df::item_element> item, core::file_path path, const core::file_size size,
                              const core::date_t modified, const df::item_online_status online_status,
                              const uint32_t existing_crc, const uint32_t crc)
{
	_async.queue_ui([this, item = std::move(item), path, size, modified, online_status, existing_crc, crc]
	{
		const auto current_item = item.lock();

		// Size alone does not identify content: a file replaced by one of the same length is a
		// different file, and its modified time is what says so.
		if (!current_item || current_item->path() != path || current_item->file_size() != size ||
		    current_item->file_modified() != modified || current_item->online_status() != online_status ||
		    current_item->crc32c() != existing_crc)
		{
			return;
		}

		save_crc(path, {modified, size.to_int64()}, crc);
		current_item->crc32c(crc);
		// A checksum changes no tile geometry, so a redraw is enough; relayout here re-wrapped the
		// grid under the pointer while duplicate detection worked through a folder.
		_async.invalidate_view(view_invalid::view_redraw | view_invalid::presence);
	});
}

void index_state::queue_load_thumbnail(const df::item_element_ptr& item, const view_invalid invalid)
{
	if (!item || item->has_thumb()) return;

	// The database hop copies this lambda, so the item crosses a worker queue: ui_owned_ptr hands
	// the final reference back to the UI thread if a truncated queue drops it there.
	auto load_from_source = [this, item = ui_owned(_async, item), invalid]
	{
		if (item->has_thumb())
		{
			queue_stage_thumbnails({item.shared()});
			_async.invalidate_view(invalid);
			return;
		}

		df::item_set items;
		item->add_to(items);

		if (item->online_status() == df::item_online_status::offline)
		{
			queue_scan_offline_thumbnails(items, false, invalid);
		}
		else if (item->should_load_thumbnail())
		{
			auto requests = make_scan_requests(items, true);
			_async.queue_async(async_queue::scan_folder, [this, requests = std::move(requests), invalid]
			{
				core::scope_locked_inc thumbnailing(thumbnailing_items);
				scan_items(requests, false, true, false, {});
				_async.invalidate_view(invalid);
			});
		}
	};

	if (item->begin_db_thumbnail_query())
	{
		item->db_thumbnail_query_in_flight(true);
		df::item_set items;
		item->add_to(items);
		auto requests = database::make_thumbnail_requests(items);
		_async.queue_database([this, requests = std::move(requests), load_from_source](const database& db)
		{
			// Publishes the answer, which releases the hold before load_from_source looks.
			db.load_thumbnails(*this, requests);
			_async.queue_ui(load_from_source);
		});
	}
	else
	{
		load_from_source();
	}
}

void index_state::queue_scan_offline_thumbnails(const df::item_set& items, const bool visible_only,
                                                const view_invalid invalid)
{
	// Cloud (OneDrive) thumbnail fetch for VISIBLE offline placeholders. Unlike the visible plan's
	// local scans (load_visible_thumbnails), this is not replaced by the next request: it is
	// re-enqueued on every layout to drive the view_state::tick retry of icon-only items, and a
	// cancel token would let each re-enqueue cancel the in-flight batch and strand its pre-marked
	// items. Instead, staying on the visible set is done PER ITEM: each item carries an is_visible()
	// flag maintained by items_view::update_visible_items_list, and the batch skips (and re-arms) any
	// item that has scrolled out of view since it was queued -- so scrolling around a large folder
	// abandons stale screenfuls instead of grinding through them. The worker cannot read that
	// UI-owned flag, so a batch counter tells it when a newer visible set has been queued and the
	// rest of its own items are stale. Items are marked shell_thumbnail_pending up front to
	// de-duplicate concurrent batches; that flag is cleared on every exit path (fetched, skipped or
	// failed) so nothing is ever left stuck pending.

	core::assert_true(platform::is_ui_thread());

	struct request
	{
		std::weak_ptr<df::item_element> lifetime;
		core::file_path path;
		core::date_t modified;
		uint64_t generation = 0;
		bool eligible = false;
		bool abandoned = false;
	};

	struct result
	{
		request source;
		platform::get_cached_file_properties_response response = platform::get_cached_file_properties_response::fail;
		df::const_image_ptr thumbnail;
	};

	std::vector<request> requests;
	requests.reserve(items.size());
	for (const auto& i : items.items())
	{
		const auto eligible = (!visible_only || i->is_visible()) && !i->is_folder() &&
		                      i->online_status() == df::item_online_status::offline;
		requests.emplace_back(i, i->path(), i->file_modified(), i->begin_thumbnail_request(), eligible);
	}

	// The single-item hover path does not supersede a visible batch.
	const auto batch = visible_only ? ++_offline_thumbnail_batch : _offline_thumbnail_batch.load();

	_async.queue_async(async_queue::cloud,
	                   [this, requests = std::move(requests), visible_only, batch, invalid]() mutable
	{
		core::scope_locked_inc thumbnailing(thumbnailing_items);
		std::vector<result> results;
		results.reserve(requests.size());

		for (auto& request : requests)
		{
			// On shutdown the UI publication pass will not run at all, so there is nothing left to
			// clear and the remaining requests are simply dropped.
			if (platform::is_closing()) break;

			// A newer visible set has been queued, so the rest of this batch is stale. Report it as
			// abandoned rather than breaking out: the UI pass must still clear every pending claim, and
			// items that are still visible are re-armed for the next retry pass.
			if (visible_only && batch != _offline_thumbnail_batch.load(std::memory_order_relaxed))
			{
				request.abandoned = true;
			}

			if (!request.eligible || request.abandoned)
			{
				results.emplace_back(request, platform::get_cached_file_properties_response::pending, nullptr);
				continue;
			}

			df::const_image_ptr shell_thumb;
			const auto response = read_shell_thumbnail(request.path, setting.thumbnail_max_dimension, true,
			                                           shell_thumb);
			result completed{request, response, {}};

			if (response == platform::get_cached_file_properties_response::ok && is_valid(shell_thumb))
			{
				// Downscale/re-encode to the thumbnail size budget, matching scan_offline_item.
				files ff;

				auto thumbnail_image = shell_thumb;
				const auto max_extent = setting.thumbnail_max_dimension;
				const auto thumb_extent = thumbnail_image->dimensions();

				if (max_extent.cx < thumb_extent.cx || max_extent.cy < thumb_extent.cy)
				{
					auto surf = ff.image_to_surface(thumbnail_image, max_extent, false, {}, decode_intent::thumbnail);
					thumbnail_image = ff.surface_to_thumbnail(surf);
				}

				if (is_valid(thumbnail_image) && thumbnail_image->data().size() < core::two_fifty_six_k)
				{
					completed.thumbnail = thumbnail_image;
					save_thumbnail(request.path, thumbnail_image, {}, request.modified);
				}
			}

			results.emplace_back(std::move(completed));
		}

		_async.queue_ui([this, results = std::move(results), visible_only, invalid]() mutable
		{
			auto geometry_changed = false;
			for (auto& completed : results)
			{
				const auto item = completed.source.lifetime.lock();
				if (!item || !item->is_current_thumbnail_request(completed.source.generation)) continue;

				item->shell_thumbnail_pending(false);
				if (!completed.source.eligible || (visible_only && !item->is_visible()) || item->is_folder() ||
				    item->online_status() != df::item_online_status::offline)
				{
					continue;
				}

				if (completed.source.abandoned)
				{
					// Superseded by a newer visible set before it was fetched - re-arm it for the retry
					// pass without spending one of its bounded provider attempts.
					item->shell_thumbnail_retry_pending(true, false);
					continue;
				}

				if (is_valid(completed.thumbnail))
				{
					core::bump(df::thumbnail_perf.published_shell);
					const auto previous_dims = item->layout_dims();
					const auto previous_orientation = item->layout_orientation();
					item->thumbnail(std::move(completed.thumbnail), {}, completed.source.modified, true);
					geometry_changed = geometry_changed || previous_dims != item->layout_dims() ||
					                   previous_orientation != item->layout_orientation();
					item->stage_thumbnail_surface(_async);
				}
				else if (completed.response == platform::get_cached_file_properties_response::pending)
				{
					core::bump(df::thumbnail_perf.shell_retries);
					item->shell_thumbnail_retry_pending(true);
				}
				else
				{
					core::bump(df::thumbnail_perf.load_failures);
					item->failed_loading_thumbnail(true);
				}
			}

			_async.invalidate_view(invalid | (geometry_changed ? view_invalid::view_layout : view_invalid::none));
		});
	});
}

// Both passes walk the whole index, and apply_scan_result raises view_invalid::index_summary per
// scanned item, so a request arrives on every UI drain while a scan is running. The delay collapses
// that burst into one pass; the queue holds it, so no worker thread is spent waiting it out.
constexpr uint32_t summary_debounce_ms = 333;

void index_state::queue_update_predictions()
{
	const auto generation = ++_predictions_generation;

	_async.queue_async_after(async_queue::index_predictions_single, summary_debounce_ms, [this, generation]
	{
		if (platform::is_closing()) return;
		if (generation != _predictions_generation.load()) return;

		update_predictions();
		if (generation != _predictions_generation.load()) return;

		// Predictions feed the sidebar, and listed items through the presence update_predictions asks
		// for; asking for refresh_items here closed a cycle that never reached a steady state. Counts
		// only: nothing about which rows exist has changed, so rebuilding them would discard every
		// sidebar text layout to publish a number.
		_async.invalidate_view(view_invalid::sidebar_counts);
		// Hashes saved since the last pass changed folders the search index read; it decides on its own
		// queue whether that is worth reading the collection again.
		queue_update_search_index();
	});
}

void index_state::queue_update_summary()
{
	uint64_t generation;
	{
		core::exclusive_lock lock(_summary_rw);
		generation = ++_summary_generation;
	}

	_async.queue_async_after(async_queue::index_summary_single, summary_debounce_ms, [this, generation]
	{
		if (platform::is_closing()) return;
		{
			core::shared_lock lock(_summary_rw);
			if (generation != _summary_generation) return;
		}

		update_summary(generation);
		{
			core::shared_lock lock(_summary_rw);
			if (generation != _summary_generation) return;
		}
		// update_summary already asked for the rebuild its new vocabulary needs; this only has to
		// re-earn the counts that vocabulary changed.
		_async.invalidate_view(view_invalid::sidebar_counts);
		queue_update_search_index();
	});
}

void index_state::queue_validate_changed_folders(const core::unique_folders& paths)
{
	// Each folder's node as the change is reported. The scan of an item a listing shows validates its folder too, and
	// can publish the change before this pass does, which then finds nothing left to change - and that scan asks for
	// no re-query. A node replaced since now is a change all the same.
	std::vector<std::pair<core::folder_path, df::index_folder_item_ptr>> reported;
	reported.reserve(paths.size());
	for (const auto& path : paths) reported.emplace_back(path, _items.find(path));

	_async.queue_async(async_queue::scan_folder, [this, reported = std::move(reported)]
	{
		const auto permit = _faces->scan_io().start_index();
		if (!permit) return;
		const auto now = core::utc_now();
		auto changed = false;
		auto member_changed = false;

		for (const auto& [path, node_reported] : reported)
		{
			// A large set is still a bounded walk, but nothing here is worth holding a worker open
			// for while the application is closing.
			if (platform::is_closing()) return;
			const auto node = validate_folder(path, true, now);
			const auto updated = node.was_updated || (node.folder && node.folder != node_reported);
			changed |= updated;
			member_changed |= updated && node.folder && node.folder->is_in_collection;
		}

		if (changed)
		{
			// As scan_folder asks: a member folder that lost or gained files moves duplicate sets and
			// the summary, and nothing else recomputes them for a deletion.
			_async.invalidate_view(member_changed ? view_invalid::refresh_items | view_invalid::index_summary
			                                      : view_invalid::refresh_items);
		}
	});
}

void index_state::queue_deferred_validation(const folder_path folder_path, const bool rescan)
{
	{
		core::exclusive_lock lock(_deferred_validations_rw);
		const auto [found, inserted] = _deferred_validations.try_emplace(folder_path, rescan);

		if (!inserted)
		{
			found->second = found->second || rescan;
			return;
		}
	}

	_async.queue_async(async_queue::scan_folder, [this, folder_path]
	{
		// Claimed before the pass rather than after, so a pass that gives up again queues the next.
		auto rescan = false;
		{
			core::exclusive_lock lock(_deferred_validations_rw);
			const auto found = _deferred_validations.find(folder_path);

			if (found != _deferred_validations.end())
			{
				rescan = found->second;
				_deferred_validations.erase(found);
			}
		}

		if (platform::is_closing()) return;

		const auto now = core::utc_now();
		auto changed = false;

		if (rescan)
		{
			changed = scan_folder(folder_path, is_in_collection(folder_path), now);
		}
		else
		{
			const auto permit = _faces->scan_io().start_index();
			if (!permit) return;
			const auto node = validate_folder(folder_path, true, now);
			changed = node.was_updated;
			if (changed && node.folder && node.folder->is_in_collection)
			{
				_async.invalidate_view(view_invalid::index_summary);
			}
		}

		if (changed)
		{
			_async.invalidate_view(view_invalid::refresh_items);
		}
	});
}

void index_state::queue_scan_folder(const core::folder_path path)
{
	_async.queue_async(async_queue::scan_folder, [this, path]
	{
		const auto now = core::utc_now();
		scan_folder(path, is_in_collection(path), now);
	});
}

void index_state::queue_scan_folders(core::unique_folders paths)
{
	_async.queue_async(async_queue::scan_folder, [this, paths = std::move(paths)]
	{
		const auto now = core::utc_now();
		auto changed = false;

		for (const auto& path : paths)
		{
			if (platform::is_closing()) return;
			changed |= scan_folder(path, is_in_collection(path), now);
		}

		// Only a folder that differs needs the search re-run, and only the batch asks for it: the
		// recursive per-folder path would re-open the search once per folder it walked.
		_async.invalidate_view(changed ? view_invalid::view_layout | view_invalid::refresh_items
		                               : view_invalid::view_layout);
	});
}

void index_state::merge_folder(const folder_path folder_path, const db_items_t& items)
{
	const auto found_in_index = _items.find(folder_path);
	df::index_folder_item_ptr folder_node;
	struct cached_db_item
	{
		core::cached path;
		prop::item_metadata_ptr metadata;
		core::date_t metadata_scanned;
		uint32_t crc32c = 0;
		df::picture_hashes_ptr phash;
	};

	std::vector<cached_db_item> prepared_items;
	prepared_items.reserve(items.size());

	// Values read from names are not stored, so each video's are read again as its row loads: a better
	// reading of names reaches every item without a rescan.
	const auto library = library_kind_of(folder_path);
	const auto folder_name = folder_path.name();
	const auto parent_name = folder_path.parent().name();

	for (const auto& item : items)
	{
		if (item.metadata && files::file_type_from_name(item.path)->has_trait(file_traits::video_metadata))
		{
			const auto name = item.path.sv();
			const auto ext_pos = core::find_ext(name);
			derive_name_values(*item.metadata, ext_pos == std::string_view::npos ? name : name.substr(0, ext_pos),
			                   folder_name, parent_name, library);
		}

		prepared_items.emplace_back(item.path, item.metadata, item.metadata_scanned, item.crc32c,
		                            picture_hashes_from_db(item.phash));
	}

	if (found_in_index && !found_in_index->files.empty())
	{
		// Rows whose hashes describe bytes the file no longer holds. Cleared from the database as well
		// as kept off the node, or every later launch would load them back.
		std::vector<core::file_path> stale_hashes;

		_items.update_folder(folder_path, [&](const df::index_folder_item_ptr& current_folder)
		{
			core::assert_true(std::is_sorted(current_folder->files.begin(), current_folder->files.end()));

			auto file_first = prepared_items.begin();
			const auto file_last = prepared_items.end();
			auto old_first = current_folder->files.begin();
			const auto old_last = current_folder->files.end();

			while (file_first != file_last && old_first != old_last)
			{
				const auto d = icmp(file_first->path, old_first->name);

				if (d < 0)
				{
					// skip: only in new
					++file_first;
				}
				else if (d > 0)
				{
					// skip: only in old
					++old_first;
				}
				else
				{
					// merge: in both
					//
					// A node that is already here was built by a validation that ran ahead of the cache -
					// usually the startup query for the folder on screen - so it carries the file's
					// modified time. The row is judged against it the way validate_folder judges a node
					// loaded from the database: a row scanned before the file last changed describes
					// bytes that are gone. Adopting its hashes kept an edited file's old checksum for
					// every session after, since nothing on the node then read as changed, and paired
					// it with an untouched copy as identical.
					const auto live_modified = old_first->file_modified.load();
					const auto row_describes_file = !live_modified.is_valid() ||
					                                !(file_first->metadata_scanned < live_modified);

					// What this session has already scanned is newer than anything the row recorded.
					const auto live_is_newer = old_first->metadata.load() != nullptr &&
					                           !(old_first->metadata_scanned.load() < file_first->metadata_scanned);

					if (!live_is_newer)
					{
						old_first->metadata = file_first->metadata;
						old_first->metadata_scanned = file_first->metadata_scanned;
					}

					if (row_describes_file)
					{
						if (old_first->crc32c.load() == 0) old_first->crc32c = file_first->crc32c;
						if (!old_first->phash.load()) old_first->phash = file_first->phash;
					}
					else if (file_first->crc32c != 0 || file_first->phash)
					{
						stale_hashes.emplace_back(folder_path.combine_file(old_first->name));
					}

					old_first->calc_search_presence();
					++file_first;
					++old_first;
				}
			}

			// the merged metadata can both add and remove bits, so rebuild the summary rather than
			// OR-ing into the stale one
			current_folder->reset_search_presence();
			return true;
		});

		if (!stale_hashes.empty())
		{
			std::vector<item_db_write> writes;
			writes.reserve(stale_hashes.size());

			for (const auto& path : stale_hashes)
			{
				item_db_write write;
				write.path = path;
				write.clear_hashes = true;
				writes.emplace_back(std::move(write));
			}

			enqueue_db_writes(std::move(writes));
		}
	}
	else
	{
		df::index_item_infos files;
		files.resize(std::distance(prepared_items.begin(), prepared_items.end()));
		auto node = files.begin();

		for (auto i = prepared_items.begin(); i != prepared_items.end(); ++i)
		{
			const auto metadata = i->metadata;
			const auto id = i->path;
			const auto* const mt = files::file_type_from_name(i->path);

			auto& file_node = *node;
			file_node.name = id;
			file_node.ft = mt;
			file_node.metadata = metadata;
			file_node.crc32c = i->crc32c;
			file_node.phash = i->phash;
			file_node.metadata_scanned = i->metadata_scanned;

			file_node.calc_search_presence();
			++node;
		}

		core::assert_true(std::is_sorted(files.begin(), files.end()));

		folder_node = std::make_shared<df::index_folder_item>(std::move(files));
		folder_node->name = folder_path.name();

		if (found_in_index)
		{
			// the replacement stands in for the same folder, so it must keep what the scan learned
			folder_node->is_in_collection = found_in_index->is_in_collection.load();
			folder_node->is_excluded = found_in_index->is_excluded.load();
			folder_node->is_read_only = found_in_index->is_read_only;
			folder_node->volume = found_in_index->volume;
			folder_node->created = found_in_index->created;
			folder_node->modified = found_in_index->modified;
			folder_node->child_folders = found_in_index->folders_snapshot();
		}

		folder_node->reset_search_presence();
		_items.replace(folder_path, folder_node);
	}
}
