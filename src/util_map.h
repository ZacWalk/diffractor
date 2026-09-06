// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Diffractor-specific path/text collection aliases, folder grouping, and collection
// root exclusion rules built on libdesktop's core::map primitives.

#pragma once

#include "libdesktop/core/map.h"

#include <algorithm>
#include <span>
#include <string_view>
#include <vector>

namespace df
{
	struct path_iless
	{
		using is_transparent = void;

		static bool operator()(const core::file_path l, const core::file_path r) { return l.icmp(r) < 0; }

		static bool operator()(const std::string_view l, const std::string_view r) { return core::icmp(l, r) < 0; }

		static bool operator()(const core::folder_path l, const core::folder_path r) { return l.compare(r) < 0; }
	};

	// Ordering for a path held only as a string, under the identity rule in libdesktop's path.h.
	// Distinct from path_iless, which folds case unconditionally because it orders text rather than paths.
	struct path_key_less
	{
		using is_transparent = void;

		static bool operator()(const std::string_view l, const std::string_view r)
		{
			return core::compare_path_key(l, r) < 0;
		}
	};

	using string_counts = core::hash_map<std::string_view, core::int_counter, core::ihash, core::ieq>;
	using dense_string_counts = core::dense_hash_map<std::string_view, core::int_counter, core::ihash, core::ieq>;
	using folder_counts = core::hash_map<core::folder_path, core::int_counter, core::ihash, core::ieq>;
	using unique_paths = core::hash_set<core::file_path, core::ihash, core::ieq>;
	using unique_strings = core::hash_set<core::cached, core::ihash, core::ieq>;
	using dense_unique_strings = core::hash_set<core::cached, core::ihash, core::ieq>;

	// Groups a flat sequence by the folder each element belongs to, replacing
	// hash_map<folder_path, std::vector<T>>.
	//
	// That map costs a node plus a separately grown vector per folder and copies every element into
	// its bucket. This holds two contiguous arrays - one index per element and one record per folder -
	// so nothing is copied and nothing is allocated per group.
	//
	// Groups appear in first-seen order and elements keep their input order within a group.
	class folder_groups
	{
	public:
		struct group
		{
			core::folder_path folder;
			uint32_t first = 0;
			uint32_t count = 0;
		};

		struct include_all
		{
			template <typename T> static bool operator()(const T&) { return true; }
		};

		template <typename Range, typename FolderOf, typename Include = include_all>
		void build(const Range& elements, FolderOf folder_of, Include include = {})
		{
			clear();

			const auto n = static_cast<uint32_t>(std::size(elements));
			_group_of.assign(n, 0);

			uint32_t i = 0;

			for (const auto& element : elements)
			{
				if (include(element))
				{
					const auto g = find_or_add(folder_of(element));
					_group_of[i] = g + 1;
					_groups[g].count += 1;
				}

				++i;
			}

			uint32_t next = 0;

			for (auto& g : _groups)
			{
				g.first = next;
				next += g.count;
				g.count = 0; // refilled by the scatter below
			}

			_order.resize(next);

			for (i = 0; i < n; ++i)
			{
				const auto g = _group_of[i];

				if (g != 0)
				{
					auto& rec = _groups[g - 1];
					_order[rec.first + rec.count] = i;
					rec.count += 1;
				}
			}
		}

		const std::vector<group>& groups() const { return _groups; }
		bool empty() const { return _groups.empty(); }

		// Indices into the sequence build() was given. Valid until the next build().
		std::span<const uint32_t> elements(const group& g) const { return {_order.data() + g.first, g.count}; }

		void clear()
		{
			_groups.clear();
			_order.clear();
			_group_of.clear();
			std::ranges::fill(_table, slot{});
			_table_count = 0;
		}

	private:
		struct slot
		{
			uint32_t key = 0; // 0 marks an empty slot
			uint32_t group = 0;
		};

		std::vector<group> _groups;
		std::vector<uint32_t> _order;
		std::vector<uint32_t> _group_of; // per element, group + 1; 0 when excluded
		std::vector<slot> _table;
		uint32_t _table_count = 0;

		// FNV-1a avalanches poorly in the low bits the mask selects.
		static constexpr uint32_t mix(uint32_t x)
		{
			x ^= x >> 16;
			x *= 0x7feb352du;
			x ^= x >> 15;
			x *= 0x846ca68bu;
			x ^= x >> 16;
			return x;
		}

		uint32_t find_or_add(const core::folder_path folder)
		{
			auto key = static_cast<uint32_t>(core::ihash{}(folder));
			if (key == 0) key = 1;

			if (!_table.empty())
			{
				const auto mask = static_cast<uint32_t>(_table.size()) - 1;
				auto i = mix(key) & mask;

				while (_table[i].key != 0)
				{
					// Interning is case sensitive, so a second spelling of one folder is a distinct
					// handle with the same case-insensitive hash, and has to compare equal here.
					if (_table[i].key == key && core::ieq{}(_groups[_table[i].group].folder, folder))
					{
						return _table[i].group;
					}

					i = (i + 1) & mask;
				}
			}

			const auto g = static_cast<uint32_t>(_groups.size());
			_groups.push_back({folder, 0, 0});
			insert(key, g);
			return g;
		}

		void insert(const uint32_t key, const uint32_t group)
		{
			if (_table.empty() || (static_cast<size_t>(_table_count) + 1) * 4 >= _table.size() * 3) grow();

			const auto mask = static_cast<uint32_t>(_table.size()) - 1;
			auto i = mix(key) & mask;
			while (_table[i].key != 0) i = (i + 1) & mask;
			_table[i] = {key, group};
			++_table_count;
		}

		void grow()
		{
			std::vector<slot> next(_table.empty() ? 16u : _table.size() * 2);
			const auto mask = static_cast<uint32_t>(next.size()) - 1;

			for (const auto& s : _table)
			{
				if (s.key == 0) continue;
				auto i = mix(s.key) & mask;
				while (next[i].key != 0) i = (i + 1) & mask;
				next[i] = s;
			}

			_table.swap(next);
		}
	};

	struct index_roots
	{
		core::unique_folders folders;
		unique_paths files;
		core::unique_folders excludes;
		unique_strings exclude_wildcards;

		index_roots() noexcept = default;
		index_roots(const index_roots&) = default;
		index_roots& operator=(const index_roots&) = default;
		index_roots(index_roots&&) noexcept = default;
		index_roots& operator=(index_roots&&) noexcept = default;
	};

	bool is_excluded(const index_roots& roots, core::folder_path path);
}
