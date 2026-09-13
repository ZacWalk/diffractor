// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Search query parsing and matching. Parses user search text into filters and
// matches individual index records against them; query execution over the index lives in
// model_index.cpp.

#include "pch.h"
#include <sstream>
#include "model_search.h"
#include "model_faces_search.h"
#include "model_index.h"
#include "model_items.h"
#include "model_locations.h"
#include "model_tokenizer.h"

core_assert_movable(df::search_t);
core_assert_movable(df::search_term);

// A search result is returned by value for every candidate an ordinary search examines, and one is
// stored per listed item. The related distance sits in padding the type already had, so relations
// cost that path nothing; this fails if a later field pushes the type into another word.
static_assert(sizeof(df::search_result) <= sizeof(void*) * 2 + 8);

constexpr static auto sv_duplicates = df::word_duplicates;
constexpr static auto sv_remote = df::word_remote;
constexpr static auto sv_panorama = df::word_panorama;
constexpr static auto sv_movie = df::word_movie;
constexpr static auto sv_episode = df::word_episode;
constexpr static auto sv_in_progress = df::word_in_progress;

void df::search_t::clear_date_properties()
{
	std::erase_if(_terms, [](auto&& v) { return v.is_date(); });
	_raw.clear();
}

// The file a path names by its spelling: a name after the last separator, in a folder that is a path.
static std::optional<core::file_path> file_named_by(const std::string_view text)
{
	const auto last_slash = core::find_last_slash(text);
	const auto has_file_name = last_slash != std::string_view::npos && last_slash + 1 < text.size();
	const auto parent = has_file_name ? text.substr(0, last_slash) : std::string_view{};
	const auto has_drive_parent = parent.size() == 2 && parent[1] == ':';

	if (!has_file_name || (!core::is_path(parent) && !has_drive_parent))
	{
		return std::nullopt;
	}

	const core::file_path file(text);
	if (!file.is_valid()) return std::nullopt;
	return file;
}

static df::search_t file_search(const core::file_path& file)
{
	df::search_t result;
	result.add_selector(core::item_selector(file.folder())).with(file.name());
	return result;
}

// What a UNC spelling names short of a share. "\\" names nothing. "\\server" and "\\server\" name a
// server: a place whose folders are the shares it offers. Off Windows a leading backslash is an
// ordinary name character, so there is no server to name.
enum class unc_root
{
	none,
	nothing,
	server,
};

static unc_root unc_root_of(const std::string_view trimmed)
{
	if (trimmed.size() < 2 || !core::is_path_sep(trimmed[0]) || !core::is_path_sep(trimmed[1])) return unc_root::none;

	const auto share_separator = trimmed.find_first_of("\\/", 2);
	if (trimmed.size() == 2 || share_separator == 2) return unc_root::nothing;
	if (share_separator != std::string_view::npos && share_separator + 1 != trimmed.size()) return unc_root::none;
	return core::windows_path_semantics ? unc_root::server : unc_root::nothing;
}

df::search_t df::search_t::parse_path(const std::string_view text)
{
	search_t result;

	// A server is no folder, so asking the file system whether it exists would only wait on the network to
	// say no. It is a place all the same, and opening it lists its shares.
	if (const auto trimmed = core::trim(text); unc_root_of(trimmed) == unc_root::server)
	{
		result.add_selector(item_selector(trimmed));
		return result;
	}

	const folder_path folder(text);

	if (folder.is_drive() || platform::exists(folder))
	{
		result.add_selector(item_selector(folder));
	}
	else if (const auto file = file_named_by(text); file && platform::exists(*file))
	{
		result = file_search(*file);
	}

	return result;
}

// Issue #139: a path that contains spaces is wrapped in double quotes so it reads (and re-parses)
// as a single search term. Only whitespace forces quotes - core::need_quotes also fires on the colon
// in every Windows drive path, and quoting those would change what the address box shows for input
// that never needed it. Already-quoted text is returned unchanged.
std::string df::quote_path_term(const std::string_view path)
{
	if (!path.contains(' ')) return std::string(path);
	if (path.front() == '\"' || path.front() == '\'') return std::string(path);

	std::string result;
	result.reserve(path.size() + 2);
	result += '\"';
	result.append(path);
	result += '\"';
	return result;
}

static std::string auto_quote_search_input(const std::string_view text)
{
	const auto trimmed = core::trim(text);

	if (!core::is_path(trimmed)) return std::string(text);

	auto quoted = df::quote_path_term(trimmed);

	// Nothing was added, so hand back exactly what was typed rather than the trimmed form (#178).
	return quoted.size() == trimmed.size() ? std::string(text) : quoted;
}

df::search_t df::search_t::parse_from_input(const std::string_view text) const
{
	// Issue #178: preserve exactly what the user typed (including quotes and terms
	// the engine does not specially recognize) so the search bar does not silently
	// revert the input to the normalized form. The builder mutators clear _raw, so
	// it is stamped here after the search has been fully constructed.
	const auto raw = auto_quote_search_input(text);
	const auto has_selector = this->has_selector();

	if (is_path(text))
	{
		auto result = parse_path(text);

		if (!result.is_empty())
		{
			result.raw_text(raw);
			return result;
		}
	}

	if (has_selector && core::starts(text, "*."))
	{
		auto a = *this;
		const auto s = a.selectors().front();
		const item_selector sel(s.folder(), s.is_recursive(), text);
		a.clear_selectors().add_selector(sel);
		a.raw_text(raw);
		return a;
	}

	auto result = parse(text);
	const auto has_query_parts = result.has_selector() && (result.selectors().size() > 1 || !result.terms().empty());
	result.raw_text(has_query_parts ? std::string(text) : raw);
	return result;
}

namespace
{
	bool is_distance_token(const std::string_view token)
	{
		auto i = size_t{0};
		while (i < token.size() && (std::isdigit(static_cast<unsigned char>(token[i])) || token[i] == '.')) ++i;
		if (i == 0 || i == token.size()) return false;

		const auto unit = token.substr(i);
		return core::icmp(unit, "km") == 0 || core::icmp(unit, "m") == 0 || core::icmp(unit, "mi") == 0 ||
		       core::icmp(unit, "mile") == 0 || core::icmp(unit, "miles") == 0;
	}

	bool is_size_unit_token(const std::string_view token)
	{
		// Every unit format_size writes, since format_term writes it apart from its number.
		return core::icmp(token, "kb") == 0 || core::icmp(token, "mb") == 0 || core::icmp(token, "gb") == 0 ||
		       core::icmp(token, "tb") == 0;
	}
}

std::vector<search_part> df::coalesce_parts(std::vector<search_part> parts)
{
	std::vector<search_part> results;
	results.reserve(parts.size());

	for (auto& part : parts)
	{
		if (!results.empty() && part.scope.empty() && !part.confirmed_person && part.modifier.is_defaults())
		{
			auto& previous = results.back();

			// "size: 1 MB" is the canonical form format_terms emits, so the unit has to survive being
			// tokenized away from its number; otherwise re-running an unchanged query reads it as bytes.
			if (prop::from_prefix(previous.scope) == prop::file_size && !part.literal &&
			    is_size_unit_token(part.term) && core::is_probably_num(previous.term))
			{
				previous.term += part.term;
				continue;
			}

			auto& location = previous;

			// absorb only what is recognisably part of the place, so that a following word such as
			// "sunset" stays a separate text term; the first unrecognised token ends the location
			// an explicitly quoted part is the user asking for a distinct thing, so it is never absorbed
			if (find_location_scope(location.scope) && !part.literal &&
			    (part.after_comma || is_distance_token(part.term) || is_country_code(part.term)))
			{
				location.term += ", ";
				location.term += part.term;
				continue;
			}
		}

		results.emplace_back(std::move(part));
	}

	return results;
}

// The words of a search, a path among them read as a place - or, behind a minus, as a folder left out. Probing asks
// the file system whether the place is there, as typing does; without it each path reads as the place it names. A
// search of words alone keeps the text it was read from, so it shows as typed.
static df::search_t parse_parts(const std::string_view text, const bool probe)
{
	const auto trimmed = core::trim(text);
	df::search_t result;
	if (!core::is_path(trimmed)) result.raw_text(text);

	search_tokenizer t;
	const auto parts = df::coalesce_parts(t.parse(trimmed));

	for (const auto& part : parts)
	{
		if (part.scope.empty() && part.modifier.positive &&
		    (probe ? core::item_selector::can_iterate(part.term) : core::is_path(part.term)))
		{
			result.add_selector(core::item_selector(part.term));
		}
		else
		{
			result.parse_part(part);
		}
	}

	// Existing folder-plus-query parses take precedence. An unavailable absolute path is
	// still a scope, so navigation must report it rather than broadening to collection text.
	if (!result.has_selector())
	{
		std::string_view path;
		if (core::is_path(trimmed)) path = trimmed;
		else if (parts.size() == 1 && parts.front().scope.empty() && parts.front().modifier.positive &&
		         core::is_path(parts.front().term))
			path = parts.front().term;

		if (!path.empty())
		{
			result = {};
			result.add_selector(core::item_selector(path));
		}
	}

	return result;
}

df::search_t df::search_t::parse(const std::string_view text)
{
	const auto trimmed = core::trim(text);
	search_t result;
	result.raw_text(text);

	if (unc_root_of(trimmed) == unc_root::nothing)
	{
		return result;
	}

	if (is_path(trimmed))
	{
		result = parse_path(trimmed);
	}

	if (result.is_empty())
	{
		if (is_probably_selector(trimmed))
		{
			result.add_selector(item_selector(trimmed));
		}
		else
		{
			result = parse_parts(text, true);
		}
	}

	return result;
}

df::search_t df::search_t::parse_without_probing(const std::string_view text)
{
	if (unc_root_of(core::trim(text)) == unc_root::nothing)
	{
		search_t result;
		result.raw_text(text);
		return result;
	}

	return parse_parts(text, false);
}

bool df::search_t::can_be_read_from(const std::string_view text) const
{
	const auto trimmed = core::trim(text);

	if (is_empty() || unc_root_of(trimmed) == unc_root::nothing)
	{
		return false;
	}

	if (is_path(trimmed))
	{
		// The whole text as one place - a folder, its wildcard, or everything under it.
		search_t place;
		place.add_selector(item_selector(trimmed));
		if (*this == place) return true;

		if (const auto file = file_named_by(trimmed); file && *this == file_search(*file)) return true;
	}

	return *this == parse_parts(text, false);
}

// Wrapping a value so the tokenizer reads it back whole. The rule lives here alone because every
// formatted term has to agree with the tokenizer's single un-quoting rule.
std::string df::quote_term_value(const std::string_view term_text)
{
	const char quote_char = !term_text.contains('\"') ? '\"' : '\'';
	std::string result;
	result += quote_char;

	// the tokenizer has no escape, so a value containing the delimiter is doubled and un-doubled on read
	for (const auto c : term_text)
	{
		result += c;
		if (c == quote_char) result += c;
	}

	result += quote_char;
	return result;
}

// A character the tokenizer reads as more than a letter of a value - a space, a quote, an operator, a delimiter - so
// a value holding one is written quoted. The colon is the caller's to decide.
static bool is_special_term_char(const char c)
{
	return c == ' ' || c == '\t' || c == '\'' || c == '"' || c == '!' || c == '-' || c == '<' || c == '>' || c == '=' ||
	       c == '&' || c == '@' || (c != ':' && search_tokenizer::is_delimiter_char(c));
}

static std::string term_quote(const std::string_view term_text)
{
	auto has_special_char = std::ranges::any_of(term_text, is_special_term_char);

	// The tokenizer reads a bare "and" or "or" as the operator, so a term that is one of those words
	// has to be written quoted to read back as the text it is.
	if (!has_special_char && (core::icmp(term_text, "and") == 0 || core::icmp(term_text, "or") == 0 ||
	                          core::icmp(term_text, tt.query_and) == 0 || core::icmp(term_text, tt.query_or) == 0))
	{
		has_special_char = true;
	}

	if (!has_special_char)
	{
		// colons are allowed for folders or duration/time
		const auto colon_pos = term_text.find(':');

		if (colon_pos != std::string::npos)
		{
			if (colon_pos != 1) // folder
			{
				for (auto i = 0u; i < colon_pos; i++)
				{
					const auto c = term_text[i];

					if (c < '0' || c > '9')
					{
						// if not all digits, like a time ie 12:00
						has_special_char = true;
						break;
					}
				}
			}
		}
	}

	return has_special_char ? df::quote_term_value(term_text) : std::string(term_text);
}

// A search term has to read back as itself, so numbers are trimmed rather than rounded away.
static std::string trim_trailing_zeros(std::string v)
{
	if (!v.contains('.')) return v;
	while (!v.empty() && v.back() == '0') v.pop_back();
	if (!v.empty() && v.back() == '.') v.pop_back();
	return v;
}

static std::string format_search_coordinate(const double v)
{
	return trim_trailing_zeros(std::format("{:.6f}", v));
}

static std::string format_search_number(const float v)
{
	std::array<char, 64> buffer{};
	const auto [end, ec] = std::to_chars(buffer.data(), buffer.data() + buffer.size(), v);
	if (ec == std::errc{}) return {buffer.data(), end};
	return trim_trailing_zeros(std::format("{:.9g}", v));
}

// docs/locations.md#location-search: a radius reads in the same metres and kilometres a user would type.
static std::string format_search_distance(const double km)
{
	const auto m = km * 1000.0;
	if (km < 1.0) return trim_trailing_zeros(std::format("{:.4f}", m)) + "m";
	return trim_trailing_zeros(std::format("{:.4f}", km)) + "km";
}

// docs/locations.md#location-search: quotes are a fallback, not the default spelling. The parser itself decides
// whether the bare form is unambiguous, so this rule can never drift from the grammar.
static std::string quote_location_value(const std::string_view prefix, const std::string_view value,
                                        const df::search_term& term)
{
	std::string candidate(prefix);
	candidate += value;

	const auto reparsed = df::search_t::parse(candidate);

	if (reparsed.terms().size() == 1)
	{
		auto expected = term;
		expected.modifiers = df::search_term_modifier{};

		if (reparsed.terms().front() == expected) return std::string(value);
	}

	return term_quote(value);
}

static std::string format_xy(const core::xy16 xy)
{
	if (xy.y) return std::format("{}/{}", xy.x, xy.y);
	return core::to_string(xy.x);
}

static std::string format_term_value(const df::search_term& term)
{
	const auto* const t = term.key;
	const auto n = term.int_val;
	const auto d = term.float_val;
	const auto xy = term.xy_val;
	const auto n64 = term.int64_val;

	if (t->data_type == prop::data_type::string || !core::is_empty(term.text)) return term.text;
	if (t->data_type == prop::data_type::date) return prop::format_date(core::date_t::from_days(n));
	if (t == prop::f_number) return prop::format_f_num(d);
	if (t == prop::megapixels) return core::print("%1.1f", d);
	if (t == prop::dimensions) return prop::format_dimensions({xy.x, xy.y});
	if (t == prop::duration) return prop::format_duration(n);
	if (t == prop::exposure_time) return format_search_number(static_cast<float>(d)) + "s";
	if (t == prop::iso_speed) return prop::format_iso(n);
	if (t == prop::latitude) return prop::format_gps(d);
	if (t == prop::longitude) return prop::format_gps(d);
	if (t == prop::rating) return core::to_string(n);
	if (t == prop::audio_sample_rate) return core::to_string(n);
	if (t == prop::audio_channels) return prop::format_audio_channels(n);
	if (t == prop::audio_sample_type) return format_audio_sample_type(static_cast<prop::audio_sample_t>(n));
	if (t == prop::streams) return prop::format_streams(n);
	if (t == prop::track_num || t == prop::disk_num || t == prop::episode)
	{
		return format_xy(xy);
	}
	if (t == prop::orientation)
	{
		return core::to_string(n);
	}
	if (t == prop::year)
	{
		return core::to_string(n);
	}
	if (t == prop::focal_length) return format_search_number(static_cast<float>(d)) + "mm";
	if (t == prop::frame_rate) return format_search_number(static_cast<float>(d));
	if (t == prop::file_size) return platform::format_size(core::file_size(n64));
	if (t->data_type == prop::data_type::int32)
	{
		return core::to_string(n);
	}
	if (t->data_type == prop::data_type::uint32)
	{
		return core::to_string(static_cast<uint32_t>(n));
	}

	core::assert_true(false);
	return {};
}

std::string df::format_term(const search_term& term)
{
	std::ostringstream result;

	if (term.modifiers.less_than) result << "<";
	if (term.modifiers.greater_than) result << ">";
	if (term.modifiers.equals) result << "=";
	if (term.modifiers.less_than || term.modifiers.greater_than || term.modifiers.equals) result << " ";

	if (term.type == search_term_type::has_type)
	{
		const auto scope = term.modifiers.positive ? tt.query_with : tt.query_without;
		result << scope.sv();
		result << ':';
		result << ' ';
		result << term.key->name.sv();
	}
	else if (term.type == search_term_type::has_location)
	{
		const auto scope = term.modifiers.positive ? tt.query_with : tt.query_without;
		result << scope.sv();
		result << ':';
		result << ' ';
		result << "location";
	}
	else
	{
		if (!term.modifiers.positive) result << '-';

		if (term.type == search_term_type::text)
		{
			result << term_quote(term.text);
		}
		else if (term.type == search_term_type::value)
		{
			if (prop::tag == term.key)
			{
				result << '#';
				result << term_quote(format_term_value(term));
			}
			else if (prop::file_size == term.key)
			{
				// non quoted type
				result << term.key->name.sv();
				result << ':';
				result << ' ';
				result << format_term_value(term);
			}
			else if (prop::person == term.key)
			{
				// docs/faces.md#8-searching: a whole name is written quoted, so it reads back whole, and a name typed
				// unquoted is written as it was typed, so it reads back by the start of its words. Typed unquoted, it
				// holds nothing the tokenizer would read otherwise.
				result << term.key->name.sv();
				result << ':';
				result << ' ';
				result << (term.by_word_start ? term.text : quote_term_value(term.text));
				if (term.confirmed_person) result << '!';
			}
			else
			{
				result << term.key->name.sv();
				result << ':';
				result << ' ';
				result << term_quote(format_term_value(term));
			}
		}
		else if (term.type == search_term_type::media_type)
		{
			result << '@';
			result << term.fg_val->display_name(false);
		}
		else if (term.type == search_term_type::date && term.date_val.occasion != occasion_type::none)
		{
			// Only a date scope names an occasion, so one asked of any date is written as asked of the original one.
			const auto scope = term.date_val.target == date_parts_prop::created    ? tt.query_created.sv()
			                   : term.date_val.target == date_parts_prop::modified ? tt.query_modified.sv()
			                                                                       : tt.query_original.sv();
			const auto name = term.text.empty() ? core::to_lower(occasion_display_name(term.date_val.occasion, "en"))
			                                    : term.text;
			result << format_occasion_term(scope, name);
		}
		else if (term.type == search_term_type::date)
		{
			if (term.date_val.target == date_parts_prop::created)
			{
				result << tt.query_created.sv();
				result << ":";
			}
			else if (term.date_val.target == date_parts_prop::original)
			{
				result << tt.query_original.sv();
				result << ":";
			}
			else if (term.date_val.target == date_parts_prop::modified)
			{
				result << tt.query_modified.sv();
				result << ":";
			}

			if (term.date_val.age)
			{
				if (term.date_val.target == date_parts_prop::any)
				{
					result << tt.query_age.sv();
					result << ":";
				}

				result << core::to_string(term.date_val.age);
			}
			else
			{
				const auto is_month_only = term.date_val.year == 0 && term.date_val.day == 0;
				bool is_cat = false;

				if (term.date_val.year != 0)
				{
					result << core::to_string(term.date_val.year);
					is_cat = true;
				}

				if (term.date_val.month != 0)
				{
					if (is_cat) result << "-";
					result << (is_month_only ? month(term.date_val.month, true)
					                         : core::short_month(term.date_val.month, true));
					is_cat = true;
				}

				if (term.date_val.day != 0)
				{
					if (is_cat) result << "-";
					result << core::to_string(term.date_val.day);
				}
			}
		}
		else if (term.type == search_term_type::location)
		{
			const auto prefix = std::string(location_scope_name(term.level)) + ':';
			result << prefix;

			if (term.coord_val.is_valid())
			{
				// A coordinate reads back as the same "lat, lon, radius" a user could type;
				// the older `+lat+lon+km` spelling still parses.
				std::string value = format_search_coordinate(term.coord_val.latitude());
				value += ',';
				value += format_search_coordinate(term.coord_val.longitude());

				if (term.float_val > 0.0)
				{
					value += ',';
					value += format_search_distance(term.float_val);
				}

				result << value;
			}
			else
			{
				if (term.float_val > 0.0)
				{
					const auto place_query = std::string(term.text) + ", " + format_search_distance(term.float_val);
					result << quote_location_value(prefix, place_query, term);
				}
				else
				{
					result << quote_location_value(prefix, term.text, term);
				}
			}
		}
		else if (term.type == search_term_type::area)
		{
			result << "area:" << term_quote(term.text);
		}
		else if (term.type == search_term_type::extension)
		{
			result << "ext:";
			result << term.text;
		}
		else if (term.type == search_term_type::volume)
		{
			result << "volume:";
			result << term_quote(term.text);
		}
		else if (term.type == search_term_type::duplicate)
		{
			if (term.text.empty())
			{
				result << "@";
				result << sv_duplicates;
			}
			else
			{
				// A folder's copies: its path quoted always, as a path reads back only so.
				result << sv_duplicates << ":";
				result << df::quote_term_value(term.text);
			}
		}
		else if (term.type == search_term_type::remote)
		{
			result << "@";
			result << sv_remote;
		}
		else if (term.type == search_term_type::panorama)
		{
			result << "@";
			result << sv_panorama;
		}
		else if (term.type == search_term_type::film)
		{
			result << "@";
			result << sv_movie;
		}
		else if (term.type == search_term_type::episode)
		{
			result << "@";
			result << sv_episode;
		}
		else if (term.type == search_term_type::in_progress)
		{
			result << "@";
			result << sv_in_progress;
		}
		else if (term.type == search_term_type::feature)
		{
			result << "@";
			result << feature_name(term.feature());
		}
		else if (term.type == search_term_type::face_found)
		{
			result << "@face";
		}
		else if (term.type == search_term_type::face)
		{
			// The file's name and the position after it read back whole unquoted, colon and all, so it is quoted only
			// where it holds a character the tokenizer reads otherwise: IMG_1234(1).jpg:2, a comma, a quote.
			result << "face:";
			if (std::ranges::any_of(term.text, is_special_term_char)) result << quote_term_value(term.text);
			else result << term.text;
		}
		else if (term.type == search_term_type::folder)
		{
			// The folder as its selector writes it, quoted where a space or a delimiter would split it.
			result << term_quote(term.text);
		}
	}

	return result.str();
}

static void term_join(std::string& result, const df::search_term& term)
{
	if (!result.empty()) result += ' ';
	if (term.modifiers.logical_op == df::search_term_modifier_bool::m_or)
	{
		result += tt.query_or;
		result += " ";
	}
	for (auto i = 0; i < term.modifiers.begin_group; i++) result += '(';

	result += format_term(term);

	for (auto i = 0; i < term.modifiers.end_group; i++) result += ')';
}

df::search_t df::search_for_face(const std::string_view file, const int position)
{
	return search_t().with(
		search_term(search_term_type::face, faces::format_face_term(file, position), search_term_modifier(true)));
}

// What Options leaves out of On this day, as it last saved it: replaced whole, so a search reads one set whichever
// thread it runs on.
static std::atomic<std::shared_ptr<const df::on_this_day_exclusions>> s_on_this_day_exclusions;

std::shared_ptr<const df::on_this_day_exclusions> df::current_on_this_day_exclusions()
{
	static const auto none = std::make_shared<const on_this_day_exclusions>();
	auto current = s_on_this_day_exclusions.load();
	return current ? current : none;
}

void df::set_on_this_day_exclusions(on_this_day_exclusions exclusions)
{
	s_on_this_day_exclusions.store(std::make_shared<const on_this_day_exclusions>(std::move(exclusions)));
}

df::search_t df::on_this_day_search(const int month, const int day, const on_this_day_exclusions& exclusions)
{
	// Each part is written as format_terms writes it and the whole read back, so the search is the text the address
	// box shows: a folder left out with every folder in it, as `-c:\folder\**` leaves it out, and a person by their
	// whole name. A line that names no folder by its path leaves nothing out, rather than every item whose text
	// holds it.
	auto text = format_term(search_t().day(day, month, 0, date_parts_prop::original).terms().front());

	for (const auto& folder : exclusions.folders)
	{
		if (!core::is_path(folder)) continue;

		text += ' ';
		text += format_term(
			search_term::in_folder(core::item_selector(core::folder_path(folder), true), search_term_modifier(false)));
	}

	for (const auto& person : exclusions.people)
	{
		text += ' ';
		text += format_term(search_term(prop::person, person, search_term_modifier(false)));
	}

	return search_t::parse_without_probing(text);
}

static void term_join(std::string& result, const std::string_view term)
{
	if (!result.empty()) result += ' ';
	result += term_quote(term);
}

static void term_join(std::string& result, const std::string_view scope, const std::string_view term)
{
	if (!result.empty()) result += ' ';
	result += scope;
	result += ':';
	result += ' ';
	result += term_quote(term);
}

std::string df::search_t::format_terms() const
{
	const bool no_filter = _terms.empty() && !has_related();

	if (_selectors.size() == 1 && !has_media_type() && no_filter) return _selectors.front().str();

	std::string result;

	for (const auto& s : _selectors)
	{
		term_join(result, s.str());
	}

	if (has_related())
	{
		term_join(result, tt.query_related, _related.path.str());
	}

	for (const auto& t : _terms)
	{
		term_join(result, t);
	}

	return result;
}

std::string df::search_t::text() const
{
	return !core::is_empty(_raw) ? _raw : format_terms();
}

///////////////////////////////////////////////////////////////////////////
///////////////////////////////////////////////////////////////////////////
///////////////////////////////////////////////////////////////////////////
///////////////////////////////////////////////////////////////////////////

static int days_per_month(const int month, const int year = -1)
{
	if (month == 4 || month == 6 || month == 9 || month == 11)
	{
		return 30;
	}

	if (month == 2)
	{
		const auto leap_year = (year >= 0 && year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
		return leap_year ? 29 : 28;
	}

	return 31;
}

df::date_parts df::search_t::find_date_parts() const
{
	date_parts result;

	for (const auto& t : _terms)
	{
		if (t.type == search_term_type::date && t.no_modifiers() && t.date_val.occasion == occasion_type::none)
		{
			if (t.date_val.age) result.age = t.date_val.age;
			if (t.date_val.day) result.day = t.date_val.day;
			if (t.date_val.month) result.month = t.date_val.month;
			if (t.date_val.year) result.year = t.date_val.year;
			result.target = t.date_val.target;
		}
	}

	return result;
}

void df::search_t::next_date(const bool forward)
{
	auto parts = find_date_parts();

	// An occasion stays as the date beside it steps: Christmas 2019 steps to Christmas 2020.
	const auto clear_stepped_dates = [this]
	{
		std::erase_if(_terms,
		              [](const search_term& t) { return t.is_date() && t.date_val.occasion == occasion_type::none; });
		_raw.clear();
	};

	if (parts.day && parts.month)
	{
		if (forward)
		{
			// The year decides February's length, and passing only the month left it at 28 - so
			// stepping forward from the 28th of a leap February skipped the 29th entirely. A
			// year-less date still takes the 28-day reading, which is what it did before.
			const auto days_in_month = days_per_month(parts.month, parts.year ? parts.year : -1);
			parts.day += 1;

			if (parts.day > days_in_month)
			{
				parts.day = 1;
				parts.month += 1;

				if (parts.month > 12)
				{
					parts.month = 1;

					if (parts.year)
					{
						parts.year += 1;
					}
				}
			}
		}
		else
		{
			parts.day -= 1;

			if (parts.day < 1)
			{
				parts.month -= 1;

				if (parts.month < 1)
				{
					parts.month = 12;

					if (parts.year)
					{
						parts.year -= 1;
					}
				}

				parts.day = days_per_month(parts.month, parts.year ? parts.year : -1);
			}
		}

		clear_stepped_dates();
		day(parts.day, parts.month, parts.year, parts.target);
	}
	else if (parts.year && parts.month)
	{
		if (forward)
		{
			parts.month += 1;

			if (parts.month > 12)
			{
				parts.year += 1;
				parts.month = 1;
			}
		}
		else
		{
			parts.month -= 1;

			if (parts.month < 1)
			{
				parts.year -= 1;
				parts.month = 12;
			}
		}

		clear_stepped_dates();
		day(0, parts.month, parts.year, parts.target);
	}
	else if (parts.year)
	{
		parts.year += forward ? 1 : -1;
		clear_stepped_dates();
		year(parts.year, parts.target);
	}
	else if (parts.month)
	{
		if (forward)
		{
			parts.month += 1;

			if (parts.month > 12)
			{
				parts.month = 1;
			}
		}
		else
		{
			parts.month -= 1;

			if (parts.month < 1)
			{
				parts.month = 12;
			}
		}

		clear_stepped_dates();
		month(parts.month, parts.target);
	}
}

search_presence_mask df::search_t::calc_required_presence() const
{
	search_presence_mask result;

	// Presence masks are a rejection-only optimisation: every exact match must contain every
	// bit returned here. A negated term requires absence rather than presence, and an OR
	// only requires one branch, so neither can safely contribute required bits. Disable
	// the prefilter for the whole expression when OR is present; deriving common bits
	// across nested groups would require evaluating the Boolean expression tree.
	if (std::ranges::any_of(_terms, [](const search_term& term)
	{ return term.modifiers.logical_op == search_term_modifier_bool::m_or; }))
	{
		return result;
	}

	for (const auto& v : _terms)
	{
		if (!v.modifiers.positive) continue;

		switch (v.type)
		{
		case search_term_type::duplicate: result.types |= search_presence_mask::duplicates; break;
		case search_term_type::remote:
			// Only a coordinate can be remote, so the prefilter may skip everything else.
			result.types |= search_presence_mask::location;
			break;
		case search_term_type::panorama: result.types |= search_presence_mask::panorama; break;
		case search_term_type::media_type: result.types |= v.fg_val->search_presence_bit(); break;
		case search_term_type::feature:
			// Every camera's raw format is a photo, so only the photo group's items can be one.
			if (v.feature() == item_feature::raw) result.types |= file_group::photo.search_presence_bit();
			break;
		case search_term_type::value: break;
		case search_term_type::has_type: break;
		case search_term_type::date: result.types |= v.key->search_presence_bit; break;
		case search_term_type::empty: break;
		case search_term_type::text: break;
		default: break;
		}
	}

	return result;
}

df::date_parts month_and_day(const std::string_view s)
{
	df::date_parts result;
	const auto parts = core::split(s, true, [](const char c) { return c == '-' || c == '/' || c == '\\' || c == '.'; });

	if (parts.size() == 2)
	{
		const auto month = core::month(parts[0]);

		if (month != 0 && core::is_num(parts[1]))
		{
			const auto d = core::to_int(parts[1]);

			if (d >= 1 && d <= 31)
			{
				result.month = month;
				result.day = d;
			}
		}
	}

	return result;
}

// A month by its number, with or without its leading zero - the 05 or 5 of 2022-05 - or 0 for anything else.
static int month_number(const std::string_view s)
{
	if (s.empty() || s.size() > 2 || !std::ranges::all_of(s, [](const char c) { return c >= '0' && c <= '9'; }))
		return 0;

	const auto n = core::to_int(s);
	return n >= 1 && n <= 12 ? n : 0;
}

df::date_parts year_and_month(const std::string_view s)
{
	df::date_parts result;
	const auto parts = core::split(s, true, [](const char c) { return c == '-' || c == '/' || c == '\\' || c == '.'; });

	if (parts.size() == 2)
	{
		// docs/design.md#navigation-and-search: a month is read by its name, or after a dash by its number, so 2022-05
		// is May 2022 as 2022-may is.
		auto month = core::month(parts[1]);
		const auto dashed = s.size() == parts[0].size() + 1 + parts[1].size() && s[parts[0].size()] == '-';
		if (month == 0 && dashed) month = month_number(parts[1]);

		if (month != 0 && core::is_num(parts[0]))
		{
			const auto y = core::to_int(parts[0]);

			if (y > 1900 && y < 2999)
			{
				result.month = month;
				result.year = y;
			}
		}
	}

	return result;
}

// docs/design.md#navigation-and-search: the occasions' names, in English and in each language the interface is shown
// in. A date scope reads every one of them, so a search typed in one language still reads in another; completion and
// the results line offer English and the interface's own. The Russian and Ukrainian Easter is the Orthodox one.
static constexpr df::occasion_name occasion_names[] = {
	{df::occasion_type::christmas, "en", "Christmas"},
	{df::occasion_type::christmas_eve, "en", "Christmas Eve"},
	{df::occasion_type::new_year, "en", "New Year"},
	{df::occasion_type::easter, "en", "Easter"},
	{df::occasion_type::orthodox_easter, "en", "Orthodox Easter"},
	{df::occasion_type::christmas, "cs", "Vánoce"},
	{df::occasion_type::christmas_eve, "cs", "Štědrý den"},
	{df::occasion_type::new_year, "cs", "Nový rok"},
	{df::occasion_type::easter, "cs", "Velikonoce"},
	{df::occasion_type::christmas, "de", "Weihnachten"},
	{df::occasion_type::christmas_eve, "de", "Heiligabend"},
	{df::occasion_type::new_year, "de", "Neujahr"},
	{df::occasion_type::easter, "de", "Ostern"},
	{df::occasion_type::christmas, "es", "Navidad"},
	{df::occasion_type::christmas_eve, "es", "Nochebuena"},
	{df::occasion_type::new_year, "es", "Año Nuevo"},
	{df::occasion_type::easter, "es", "Pascua"},
	{df::occasion_type::christmas, "fr", "Noël"},
	{df::occasion_type::christmas_eve, "fr", "Veille de Noël"},
	{df::occasion_type::new_year, "fr", "Nouvel An"},
	{df::occasion_type::easter, "fr", "Pâques"},
	{df::occasion_type::christmas, "it", "Natale"},
	{df::occasion_type::christmas_eve, "it", "Vigilia di Natale"},
	{df::occasion_type::new_year, "it", "Capodanno"},
	{df::occasion_type::easter, "it", "Pasqua"},
	{df::occasion_type::christmas, "ja", "クリスマス"},
	{df::occasion_type::christmas_eve, "ja", "クリスマスイブ"},
	{df::occasion_type::new_year, "ja", "お正月"},
	{df::occasion_type::easter, "ja", "イースター"},
	{df::occasion_type::christmas, "ko", "크리스마스"},
	{df::occasion_type::christmas_eve, "ko", "크리스마스 이브"},
	{df::occasion_type::new_year, "ko", "새해"},
	{df::occasion_type::easter, "ko", "부활절"},
	{df::occasion_type::christmas, "pl", "Boże Narodzenie"},
	{df::occasion_type::christmas_eve, "pl", "Wigilia"},
	{df::occasion_type::new_year, "pl", "Nowy Rok"},
	{df::occasion_type::easter, "pl", "Wielkanoc"},
	{df::occasion_type::christmas, "pt", "Natal"},
	{df::occasion_type::christmas_eve, "pt", "Véspera de Natal"},
	{df::occasion_type::new_year, "pt", "Ano Novo"},
	{df::occasion_type::easter, "pt", "Páscoa"},
	{df::occasion_type::christmas, "ru", "Рождество"},
	{df::occasion_type::new_year, "ru", "Новый год"},
	{df::occasion_type::orthodox_easter, "ru", "Пасха"},
	{df::occasion_type::christmas, "tr", "Noel"},
	{df::occasion_type::christmas_eve, "tr", "Noel Arifesi"},
	{df::occasion_type::new_year, "tr", "Yılbaşı"},
	{df::occasion_type::easter, "tr", "Paskalya"},
	{df::occasion_type::christmas, "uk", "Різдво"},
	{df::occasion_type::christmas_eve, "uk", "Святвечір"},
	{df::occasion_type::new_year, "uk", "Новий рік"},
	{df::occasion_type::orthodox_easter, "uk", "Великдень"},
	{df::occasion_type::christmas, "zh", "圣诞节"},
	{df::occasion_type::christmas_eve, "zh", "平安夜"},
	{df::occasion_type::new_year, "zh", "元旦"},
	{df::occasion_type::easter, "zh", "复活节"},
};

// A name as typed, in the form the table is compared in: NFC, trimmed.
static std::string_view typed_occasion_name(const std::string_view typed, std::string& buffer)
{
	buffer = df::nfc_for_match(typed);
	return core::trim(buffer.empty() ? typed : std::string_view(buffer));
}

// One name, case and accents aside, as search compares words.
static bool is_occasion_named(const df::occasion_name& occasion, const std::string_view typed)
{
	return !typed.empty() && core::wildcard_icmp(typed, occasion.name);
}

df::occasion_type df::find_occasion(const std::string_view name)
{
	std::string buffer;
	const auto typed = typed_occasion_name(name, buffer);
	const auto found = std::ranges::find_if(occasion_names,
	                                        [typed](const occasion_name& o) { return is_occasion_named(o, typed); });
	return found != std::end(occasion_names) ? found->occasion : occasion_type::none;
}

std::string_view df::occasion_display_name(const occasion_type occasion, const std::string_view language)
{
	std::string_view english;

	for (const auto& o : occasion_names)
	{
		if (o.occasion != occasion) continue;
		if (o.language == language) return o.name;
		if (english.empty() && o.language == "en") english = o.name;
	}

	return english;
}

std::vector<df::occasion_name> df::occasions_named_from(const std::string_view prefix, const std::string_view language)
{
	std::string buffer;
	const auto typed = typed_occasion_name(prefix, buffer);
	std::vector<occasion_name> result;

	const auto add = [typed, &result](const std::string_view from)
	{
		for (const auto& o : occasion_names)
		{
			if (o.language != from || (!typed.empty() && !core::starts(o.name, typed))) continue;
			if (std::ranges::none_of(result, [&o](const occasion_name& r) { return r.occasion == o.occasion; }))
			{
				result.emplace_back(o);
			}
		}
	};

	if (language != "en") add(language);
	add("en");
	return result;
}

std::string df::format_occasion_term(const std::string_view scope, const std::string_view name)
{
	return std::format("{}:{}", scope, term_quote(name));
}

std::optional<df::search_t> df::occasion_search_for_word(const std::string_view word, const std::string_view language)
{
	std::string buffer;
	const auto typed = typed_occasion_name(word, buffer);

	for (const auto& o : occasion_names)
	{
		if ((o.language == "en" || o.language == language) && is_occasion_named(o, typed))
		{
			search_t result;
			result.occasion(o.occasion, date_parts_prop::original, core::to_lower(typed));
			return result;
		}
	}

	return std::nullopt;
}

std::optional<df::search_t> df::occasion_search_for_word(const std::string_view word)
{
	return occasion_search_for_word(word, setting.language);
}

core::day_t df::easter_sunday(const int year, const bool orthodox)
{
	if (orthodox)
	{
		// Meeus' Julian algorithm, then the days the Julian calendar has fallen behind the Gregorian: 13 from 1900 to
		// 2099. The date it gives is in March or April, so adding them can only reach into the next month.
		const auto a = year % 4;
		const auto b = year % 7;
		const auto c = year % 19;
		const auto d = (19 * c + 15) % 30;
		const auto e = (2 * a + 4 * b - d + 34) % 7;
		auto month = (d + e + 114) / 31;
		auto day = (d + e + 114) % 31 + 1 + (year / 100 - year / 400 - 2);
		const auto month_days = month == 3 ? 31 : 30;

		if (day > month_days)
		{
			day -= month_days;
			month += 1;
		}

		return {year, month, day};
	}

	// The anonymous Gregorian algorithm (Meeus, Jones and Butcher).
	const auto a = year % 19;
	const auto b = year / 100;
	const auto c = year % 100;
	const auto d = b / 4;
	const auto e = b % 4;
	const auto f = (b + 8) / 25;
	const auto g = (b - f + 1) / 3;
	const auto h = (19 * a + b - d - g + 15) % 30;
	const auto i = c / 4;
	const auto k = c % 4;
	const auto l = (32 + 2 * e + 2 * i - h - k) % 7;
	const auto m = (a + 11 * h + 22 * l) / 451;
	return {year, (h + l - 7 * m + 114) / 31, (h + l - 7 * m + 114) % 31 + 1};
}

bool df::is_occasion_day(const occasion_type occasion, const core::day_t& day)
{
	switch (occasion)
	{
	case occasion_type::christmas: return day.month == 12 && day.day >= 24 && day.day <= 26;
	case occasion_type::christmas_eve: return day.month == 12 && day.day == 24;
	case occasion_type::new_year: return (day.month == 12 && day.day == 31) || (day.month == 1 && day.day == 1);
	case occasion_type::easter:
	case occasion_type::orthodox_easter:
	{
		// Good Friday to Easter Monday, which never leave March, April and May, so a day's place among those months
		// is enough to count days by.
		const auto spring_day = [](const core::day_t& d)
		{
			return (d.month - 3) * 31 - (d.month > 4 ? 1 : 0) + d.day;
		};
		if (day.month < 3 || day.month > 5) return false;

		const auto sunday = easter_sunday(day.year, occasion == occasion_type::orthodox_easter);
		const auto from_sunday = spring_day(day) - spring_day(sunday);
		return from_sunday >= -2 && from_sunday <= 1;
	}
	case occasion_type::none: break;
	}

	return false;
}

namespace
{
	struct place_query
	{
		std::string name;
		double km = 0.0;
	};

	// docs/locations.md#location-search: a trailing <number><unit> component is a radius, with or without a comma.
	// Recognised only when it parses completely, so a place named like a distance still resolves.
	place_query split_place_query(const std::string_view text)
	{
		place_query result;
		result.name.assign(core::trim(text));
		if (result.name.empty()) return result;

		const auto tail = std::string_view(result.name);
		auto unit_start = tail.size();
		while (unit_start > 0 && std::isalpha(static_cast<unsigned char>(tail[unit_start - 1]))) --unit_start;
		if (unit_start == tail.size()) return result;

		const auto unit = tail.substr(unit_start);
		double scale = 0.0;

		if (core::icmp(unit, "km") == 0) scale = 1.0;
		else if (core::icmp(unit, "m") == 0) scale = 0.001;
		else if (core::icmp(unit, "mi") == 0 || core::icmp(unit, "mile") == 0 || core::icmp(unit, "miles") == 0)
			scale = 1.609344;
		else return result;

		auto number_end = unit_start;
		while (number_end > 0 && std::isspace(static_cast<unsigned char>(tail[number_end - 1]))) --number_end;
		auto number_start = number_end;
		while (number_start > 0 &&
		       (std::isdigit(static_cast<unsigned char>(tail[number_start - 1])) || tail[number_start - 1] == '.'))
		{
			--number_start;
		}

		if (number_start == number_end || number_start == 0) return result;
		const auto separator = tail[number_start - 1];
		if (separator != ',' && !std::isspace(static_cast<unsigned char>(separator))) return result;

		const auto value = core::to_double(tail.substr(number_start, number_end - number_start));
		if (value <= 0.0) return result;

		result.km = value * scale;
		result.name.erase(number_start);
		while (!result.name.empty() && std::isspace(static_cast<unsigned char>(result.name.back())))
			result.name.pop_back();
		if (!result.name.empty() && result.name.back() == ',') result.name.pop_back();
		while (!result.name.empty() && std::isspace(static_cast<unsigned char>(result.name.back())))
			result.name.pop_back();
		return result;
	}

	// docs/locations.md#location-search: "lat, lon" is a coordinate, not a place name. Both parts must be
	// numbers in range, so a place whose name contains digits still resolves by name.
	bool split_coordinate(const std::string_view text, gps_coordinate& coord)
	{
		const auto comma = text.find(',');
		if (comma == std::string_view::npos) return false;

		const auto lat_text = core::trim(text.substr(0, comma));
		const auto lon_text = core::trim(text.substr(comma + 1));
		if (lat_text.empty() || lon_text.empty()) return false;

		const auto is_number = [](const std::string_view v)
		{
			auto digits = 0;
			auto decimal = false;

			for (size_t i = 0; i < v.size(); ++i)
			{
				const auto c = v[i];
				if (std::isdigit(static_cast<unsigned char>(c))) ++digits;
				else if (c == '.' && !decimal) decimal = true;
				else if ((c == '+' || c == '-') && i == 0) continue;
				else return false;
			}

			return digits > 0;
		};

		if (!is_number(lat_text) || !is_number(lon_text)) return false;

		const auto lat = core::to_double(lat_text);
		const auto lon = core::to_double(lon_text);
		if (std::fabs(lat) > 90.0 || std::fabs(lon) > 180.0) return false;

		coord = gps_coordinate(lat, lon);
		return coord.is_valid();
	}
}

void df::search_t::parse_part(const search_part& part)
{
	const auto* type = prop::from_prefix(part.scope);

	// docs/design.md#navigation-and-search: a minus before a folder's path leaves the folder out, quoted or not, and
	// whether it is there or not, since leaving out what is not there asks nothing of the file system.
	if (part.scope.empty() && !part.modifier.positive && !part.confirmed_person && core::is_path(part.term))
	{
		_terms.emplace_back(search_term::in_folder(core::item_selector(part.term), part.modifier));
		return;
	}

	if (part.confirmed_person)
	{
		auto& person = _terms.emplace_back(prop::person, part.term, part.modifier);
		person.by_word_start = !part.literal;
		person.confirmed_person = true;
		return;
	}

	// docs/faces.md#8-searching: a face spelled as its file and position, `face:` or `@face:` alike.
	if (core::icmp(part.scope, "face") == 0 || core::icmp(part.scope, "@face") == 0)
	{
		if (const auto face = faces::parse_face_term(part.term))
		{
			_terms.emplace_back(search_term_type::face, faces::format_face_term(face->file, face->position),
			                    part.modifier);
			return;
		}
	}

	if (part.scope == "@" && !part.literal)
	{
		const auto* const ft = parse_file_group(part.term);

		if (ft)
		{
			_terms.emplace_back(search_term(ft, part.modifier));
			return;
		}
	}

	if (type == prop::null)
	{
		const auto is_with = core::icmp(part.scope, "with") == 0 || core::icmp(part.scope, tt.query_with) == 0;
		const auto is_without = core::icmp(part.scope, "without") == 0 || core::icmp(part.scope, tt.query_without) == 0;

		if (is_with || is_without)
		{
			// The scope spells the polarity and a leading `-` inverts it. Everything else the tokenizer
			// read - the or/and join and the grouping parentheses - belongs to the term either way, so
			// the modifier is carried rather than rebuilt from the polarity alone.
			auto mods = part.modifier;
			mods.positive = part.modifier.positive == is_with;

			if (core::icmp(part.term, "location") == 0)
			{
				_terms.emplace_back(search_term_type::has_location, mods);
				return;
			}

			const auto* const scope_type = prop::from_prefix(part.term);

			// an unresolvable scope would build a null-key has_type term, which inverts to "match everything"
			if (scope_type != prop::null)
			{
				_terms.emplace_back(search_term(scope_type, mods));
				return;
			}
		}
		if (core::icmp(part.scope, "related") == 0 || core::icmp(part.scope, tt.query_related) == 0)
		{
			_related.path = file_path(part.term);
			return;
		}

		// docs/design.md#navigation-and-search: a folder's copies - each copy set with a member in it and one in
		// another folder, whole - by the words @duplicates takes.
		const auto names_duplicates = core::icmp(part.scope, sv_duplicates) == 0 ||
		                              core::icmp(part.scope, "duplicate") == 0 || core::icmp(part.scope, "dups") == 0 ||
		                              core::icmp(part.scope, tt.query_duplicates) == 0 ||
		                              core::icmp(part.scope, tt.query_duplicates_alt1) == 0 ||
		                              core::icmp(part.scope, tt.query_duplicates_alt2) == 0;

		if (names_duplicates && !part.term.empty())
		{
			_terms.emplace_back(search_term_type::duplicate, part.term, part.modifier);
			return;
		}
	}

	date_t date;
	auto n = core::to_int(part.term);
	auto d = core::to_double(part.term);
	auto is_num = core::is_num(part.term);
	auto is_date = date.parse(part.term) && date.is_valid();
	double d1, d2;
	int n1, n2, n3;
	search_term result;

	if (part.scope == "@")
	{
		// docs/faces.md#8-searching: `@face:IMG_1234.jpg:2` is read as `face:IMG_1234.jpg:2`.
		if (part.term.size() > 5 && core::icmp(part.term.substr(0, 5), "face:") == 0)
		{
			if (const auto face = faces::parse_face_term(part.term.substr(5)))
			{
				_terms.emplace_back(search_term_type::face, faces::format_face_term(face->file, face->position),
				                    part.modifier);
				return;
			}
		}

		// Rebuilt per call rather than held in a function static: the tt.* entries are views into
		// the loaded catalog, and switching language in-session rewrites the buffers behind them.
		const hash_map<std::string_view, search_term_type, ihash, ieq> pre_title_stop_words{
			{tt.query_duplicates, search_term_type::duplicate},
			{tt.query_duplicates_alt1, search_term_type::duplicate},
			{tt.query_duplicates_alt2, search_term_type::duplicate},
			{"dups", search_term_type::duplicate},
			{"duplicate", search_term_type::duplicate},
			{sv_duplicates, search_term_type::duplicate},
			{sv_remote, search_term_type::remote},
			{sv_panorama, search_term_type::panorama},
			{"pano", search_term_type::panorama},
			{sv_movie, search_term_type::film},
			{"movies", search_term_type::film},
			{"film", search_term_type::film},
			{"films", search_term_type::film},
			{sv_episode, search_term_type::episode},
			{"episodes", search_term_type::episode},
			{"tv", search_term_type::episode},
			{sv_in_progress, search_term_type::in_progress},
			{"watching", search_term_type::in_progress},
			{"face", search_term_type::face_found},
			{"faces", search_term_type::face_found},
		};

		const auto found_flag = pre_title_stop_words.find(part.term);

		if (found_flag != pre_title_stop_words.end())
		{
			result = search_term(found_flag->second, part.modifier);
		}
		else if (const auto* const feature = find_feature_word(part.term))
		{
			result = search_term(feature->feature, part.modifier);
		}
		else if (!part.term.empty())
		{
			// A word that names no kind is searched for as it was typed rather than dropped, so a mistyped
			// `@hdrr` finds what it finds - most often nothing - instead of quietly widening the search to all.
			result = search_term(std::string("@").append(part.term), part.modifier);
		}
	}
	else if (const auto* const location = find_location_scope(part.scope); location && location->takes_centre)
	{
		// docs/locations.md#location-search: the guessable spelling of a built-in class is accepted and
		// canonicalizes to the `@` form, so there is only ever one vocabulary to learn.
		if (core::icmp(part.term, sv_remote) == 0)
		{
			result = search_term(search_term_type::remote, part.modifier);
		}
		else
		{
			const auto pq = split_place_query(part.term);
			gps_coordinate coord;

			if (split_coordinate(pq.name, coord))
			{
				result = search_term(search_term_type::location, coord, pq.km, part.modifier);
			}
			else if (const auto loc = split_location(part.term); loc.success)
			{
				result = search_term(search_term_type::location, gps_coordinate(loc.x, loc.y), loc.z, part.modifier);
			}
			else
			{
				result = search_term(search_term_type::location, pq.name, part.modifier);
				result.float_val = pq.km;
			}
		}
	}
	else if (location)
	{
		// These resolve locations, not the raw stored field; `with:place` asks about the field.
		// Only place level takes a radius; a region or country has extent, not a centre.
		const auto is_place = location->level == location_level::place;
		const auto pq = is_place ? split_place_query(part.term) : place_query{std::string(part.term), 0.0};
		result = search_term(search_term_type::location, pq.name, part.modifier);
		result.float_val = pq.km;
		result.level = location->level;
	}
	else if (core::icmp(part.scope, "area") == 0)
	{
		result = search_term(search_term_type::area, part.term, part.modifier);
	}
	else if (core::icmp(part.scope, "ext") == 0 || core::icmp(part.scope, "extension") == 0 ||
	         core::icmp(part.scope, "type") == 0)
	{
		result = search_term(search_term_type::extension, part.term, part.modifier);
	}
	else if (core::icmp(part.scope, "volume") == 0 || core::icmp(part.scope, "vol") == 0)
	{
		result = search_term(search_term_type::volume, part.term, part.modifier);
	}
	else if (core::icmp(part.scope, "age") == 0 || core::icmp(part.scope, tt.query_age) == 0)
	{
		date_parts dd;
		dd.age = n;
		result = search_term(search_term_type::date, dd, part.modifier);
	}
	// if no property type try to guess one
	else if (type == prop::null)
	{
		// Issue #178: the word is read below as though no scope had been typed, so an unknown scope is recorded
		// for the listing to say so. With:, without: and face: are known scopes whose value was not understood.
		if (!part.scope.empty() && !part.term.empty() && core::icmp(part.scope, "with") != 0 &&
		    core::icmp(part.scope, tt.query_with) != 0 && core::icmp(part.scope, "without") != 0 &&
		    core::icmp(part.scope, tt.query_without) != 0 && core::icmp(part.scope, "face") != 0 &&
		    core::icmp(part.scope, "@face") != 0)
		{
			_unknown_scopes.push_back({part.scope, part.term});
		}

		auto scan_int = [](std::string_view& s, int& out) noexcept
		{
			while (!s.empty() && core::is_white_space(s.front())) s.remove_prefix(1);
			if (!s.empty() && s.front() == '+') s.remove_prefix(1);
			const auto* const begin = s.data();
			const auto* const end = begin + s.size();
			const auto [ptr, ec] = std::from_chars(begin, end, out);
			if (ec != std::errc{}) return false;
			s.remove_prefix(static_cast<size_t>(ptr - begin));
			return true;
		};
		auto scan_double = [](std::string_view& s, double& out) noexcept
		{
			while (!s.empty() && core::is_white_space(s.front())) s.remove_prefix(1);
			if (!s.empty() && s.front() == '+') s.remove_prefix(1);
#if defined(__cpp_lib_to_chars) && __cpp_lib_to_chars >= 201611L
			const auto* const begin = s.data();
			const auto* const end = begin + s.size();
			const auto [ptr, ec] = std::from_chars(begin, end, out);
			if (ec != std::errc{}) return false;
			s.remove_prefix(static_cast<size_t>(ptr - begin));
			return true;
#else
			const std::string copy(s);
			char* endptr = nullptr;
			const auto val = std::strtod(copy.c_str(), &endptr);
			if (endptr == copy.c_str()) return false;
			out = val;
			s.remove_prefix(static_cast<size_t>(endptr - copy.c_str()));
			return true;
#endif
		};
		auto parse_mm_ss = [&](std::string_view s, int& a, int& b) noexcept
		{
			if (!scan_int(s, a) || s.empty() || s.front() != ':') return false;
			s.remove_prefix(1);
			return scan_int(s, b);
		};
		auto parse_f_number = [&](std::string_view s, double& out) noexcept
		{
			if (!s.starts_with("f/")) return false;
			s.remove_prefix(2);
			return scan_double(s, out);
		};

		if (parse_mm_ss(part.term, n1, n2))
		{
			result = search_term(prop::duration, core::round(n1 * 60.0 + n2), part.modifier);
		}
		else if (!month_and_day(part.term).is_empty())
		{
			auto dd = month_and_day(part.term);
			result = search_term(search_term_type::date, dd, part.modifier);
		}
		else if (!year_and_month(part.term).is_empty())
		{
			auto dd = year_and_month(part.term);
			result = search_term(search_term_type::date, dd, part.modifier);
		}
		else if (is_date)
		{
			result = search_term(search_term_type::date, date_parts(date.date()), part.modifier);
		}
		else if (is_num && n >= 1 && n <= 5)
		{
			result = search_term(prop::rating, n, part.modifier);
		}
		else if (is_num && n > 1800 && n < 2100)
		{
			date_parts dd;
			dd.year = n;
			result = search_term(search_term_type::date, dd, part.modifier);
		}
		else if (core::month(part.term) != 0)
		{
			date_parts dd;
			dd.month = core::month(part.term);
			result = search_term(search_term_type::date, dd, part.modifier);
		}
		else if (parse_f_number(part.term, d1) && d1 > 0.0)
		{
			// Bare "f/N.N" term: match either as text (e.g. lens description "f/3.5-5.6")
			// OR as aperture f-number value. Wrap in a group with OR semantics. The pair stands where
			// the part stood, so a group the part opens opens before the first arm and one it closes
			// closes after the second.
			auto text_mods = part.modifier;
			text_mods.begin_group += 1;
			text_mods.end_group = 0;
			_terms.emplace_back(search_term(part.term, text_mods));

			search_term_modifier ap_mods = part.modifier;
			ap_mods.begin_group = 0;

			// Negated, the two arms have to be joined the other way round: "not either reading" is
			// "neither reading", which is De Morgan's law. Left as OR, a negated pair read as
			// "not the text OR not the aperture" - true of very nearly every photograph, so the
			// exclusion the user asked for removed almost nothing.
			ap_mods.logical_op = part.modifier.positive ? search_term_modifier_bool::m_or
			                                            : search_term_modifier_bool::m_and;
			ap_mods.end_group += 1;
			result = search_term(prop::f_number, d1, ap_mods);
		}
		else
		{
			_terms.emplace_back(search_term(part.term, part.modifier));
		}
	}
	else if (type == prop::tag)
	{
		result = search_term(type, part.term, part.modifier);
	}
	else if (type == prop::created_utc || type == prop::created_exif || type == prop::modified)
	{
		auto target = date_parts_prop::any;
		if (type == prop::modified) target = date_parts_prop::modified;
		if (type == prop::created_utc) target = date_parts_prop::created;
		if (type == prop::created_exif) target = date_parts_prop::original;

		// docs/design.md#navigation-and-search: an occasion's name is a date term for its days in every year, kept as
		// typed so it is written back in the same words.
		if (const auto occasion = find_occasion(part.term); occasion != occasion_type::none)
		{
			date_parts dd;
			dd.occasion = occasion;
			dd.target = target;
			result = search_term(search_term_type::date, dd, part.modifier);
			result.text = part.term;
		}
		else if (is_num)
		{
			if (is_num && n >= 1800 && n <= 2100)
			{
				date_parts dd;
				dd.year = n;
				dd.target = target;
				result = search_term(search_term_type::date, dd, part.modifier);
			}
			else
			{
				date_parts dd;
				dd.age = n;
				dd.target = target;
				result = search_term(search_term_type::date, dd, part.modifier);
			}
		}
		else if (!month_and_day(part.term).is_empty())
		{
			auto dd = month_and_day(part.term);
			dd.target = target;
			result = search_term(search_term_type::date, dd, part.modifier);
		}
		else if (!year_and_month(part.term).is_empty())
		{
			auto dd = year_and_month(part.term);
			dd.target = target;
			result = search_term(search_term_type::date, dd, part.modifier);
		}
		else if (core::month(part.term) != 0)
		{
			date_parts dd;
			dd.month = core::month(part.term);
			dd.target = target;
			result = search_term(search_term_type::date, dd, part.modifier);
		}
		else if (is_date)
		{
			result = search_term(search_term_type::date, date_parts(date.date(), target), part.modifier);
		}
	}
	else if (type == prop::f_number)
	{
		auto s = std::string_view(part.term);
		const bool ok = s.starts_with("f/") && (s.remove_prefix(2), [&]
		{
			while (!s.empty() && core::is_white_space(s.front())) s.remove_prefix(1);
			if (!s.empty() && s.front() == '+') s.remove_prefix(1);
#if defined(__cpp_lib_to_chars) && __cpp_lib_to_chars >= 201611L
			const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), d1);
			return ec == std::errc{};
#else
			const std::string copy(s);
			char* endptr = nullptr;
			d1 = std::strtod(copy.c_str(), &endptr);
			return endptr != copy.c_str();
#endif
		}());
		if (ok)
		{
			result = search_term(prop::f_number, d1, part.modifier);
		}
		else
		{
			result = search_term(prop::f_number, d, part.modifier);
		}
	}
	else if (type == prop::iso_speed)
	{
		auto s = std::string_view(part.term);
		bool ok = false;
		if (s.starts_with("ISO"))
		{
			s.remove_prefix(3);
			while (!s.empty() && core::is_white_space(s.front())) s.remove_prefix(1);
			if (!s.empty() && s.front() == '+') s.remove_prefix(1);
			const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), n1);
			ok = ec == std::errc{};
		}
		if (ok)
		{
			result = search_term(prop::iso_speed, n1, part.modifier);
		}
		else
		{
			result = search_term(prop::iso_speed, n, part.modifier);
		}
	}
	else if (type == prop::exposure_time)
	{
		auto scan_d = [](std::string_view& s, double& out) noexcept
		{
			while (!s.empty() && core::is_white_space(s.front())) s.remove_prefix(1);
			if (!s.empty() && s.front() == '+') s.remove_prefix(1);
#if defined(__cpp_lib_to_chars) && __cpp_lib_to_chars >= 201611L
			const auto* const begin = s.data();
			const auto [ptr, ec] = std::from_chars(begin, begin + s.size(), out);
			if (ec != std::errc{}) return false;
			s.remove_prefix(static_cast<size_t>(ptr - begin));
			return true;
#else
			const std::string copy(s);
			char* endptr = nullptr;
			const auto val = std::strtod(copy.c_str(), &endptr);
			if (endptr == copy.c_str()) return false;
			out = val;
			s.remove_prefix(static_cast<size_t>(endptr - copy.c_str()));
			return true;
#endif
		};
		auto s = std::string_view(part.term);
		if (scan_d(s, d1) && !s.empty() && s.front() == '/' && (s.remove_prefix(1), scan_d(s, d2)))
		{
			result = search_term(prop::exposure_time, d1 / d2, part.modifier);
		}
		else if (auto s2 = std::string_view(part.term); scan_d(s2, d1))
		{
			result = search_term(prop::exposure_time, d1, part.modifier);
		}
		else
		{
			result = search_term(prop::exposure_time, d, part.modifier);
		}
	}
	else if (type == prop::audio_sample_rate)
	{
		auto rate = n;

		if (core::ends(part.term, "khz"))
		{
			rate = static_cast<int>(d * 1000);
		}

		result = search_term(prop::audio_sample_rate, rate, part.modifier);
	}
	else if (type == prop::audio_sample_type)
	{
		const static hash_map<std::string_view, prop::audio_sample_t, ihash, ieq> audio_sample_types = {
			{"none", prop::audio_sample_t::none},
			{"8bit", prop::audio_sample_t::unsigned_8bit},
			{"16bit", prop::audio_sample_t::signed_16bit},
			{"24bit", prop::audio_sample_t::signed_24bit},
			{"32bit", prop::audio_sample_t::signed_32bit},
			{"64bit", prop::audio_sample_t::signed_64bit},
			{"float", prop::audio_sample_t::signed_float},
			{"double", prop::audio_sample_t::signed_double},
			{"8bit planar", prop::audio_sample_t::unsigned_planar_8bit},
			{"16bit planar", prop::audio_sample_t::signed_planar_16bit},
			{"32bit planar", prop::audio_sample_t::signed_planar_32bit},
			{"64bit planar", prop::audio_sample_t::signed_planar_64bit},
			{"float planar", prop::audio_sample_t::planar_float},
			{"double planar", prop::audio_sample_t::planar_double},
		};

		const auto found = audio_sample_types.find(part.term);

		if (found != audio_sample_types.end())
		{
			result = search_term(prop::audio_sample_type, static_cast<int>(found->second), part.modifier);
		}
		else
		{
			result = search_term(prop::audio_sample_type, n, part.modifier);
		}
	}
	else if (type == prop::audio_channels)
	{
		const static hash_map<std::string_view, int, ihash, ieq> audio_channels = {
			{"mono", 1},         {"stereo", 2},       {"3.0 surround", 3}, {"quad", 4},
			{"5.0 surround", 5}, {"5.1 surround", 6}, {"7.1 surround", 8},
		};

		const auto found = audio_channels.find(part.term);

		if (found != audio_channels.end())
		{
			result = search_term(prop::audio_channels, found->second, part.modifier);
		}
		else
		{
			result = search_term(prop::audio_channels, n, part.modifier);
		}
	}
	else if (type == prop::duration)
	{
		auto mods = part.modifier;
		auto duration = 0;

		// H:MM:SS first: "%d:%d" also matches the prefix of "1:02:03"
		auto scan_i = [](std::string_view& s, int& out) noexcept
		{
			while (!s.empty() && core::is_white_space(s.front())) s.remove_prefix(1);
			if (!s.empty() && s.front() == '+') s.remove_prefix(1);
			const auto* const begin = s.data();
			const auto [ptr, ec] = std::from_chars(begin, begin + s.size(), out);
			if (ec != std::errc{}) return false;
			s.remove_prefix(static_cast<size_t>(ptr - begin));
			return true;
		};
		auto s3 = std::string_view(part.term);
		auto s2 = std::string_view(part.term);
		if (scan_i(s3, n1) && !s3.empty() && s3.front() == ':' && (s3.remove_prefix(1), scan_i(s3, n2)) &&
		    !s3.empty() && s3.front() == ':' && (s3.remove_prefix(1), scan_i(s3, n3)))
		{
			duration = n1 * 60 * 60 + n2 * 60 + n3;
		}
		else if (scan_i(s2, n1) && !s2.empty() && s2.front() == ':' && (s2.remove_prefix(1), scan_i(s2, n2)))
		{
			duration = n1 * 60 + n2;
		}
		else
		{
			if (core::ends(part.term, "m"))
			{
				duration = n * 60;
			}
			else if (core::ends(part.term, "h"))
			{
				duration = n * 60 * 60;
			}
			else if (core::ends(part.term, "d"))
			{
				duration = n * 60 * 60 * 24;
			}
			else
			{
				duration = n;
			}
		}

		result = search_term(prop::duration, duration, mods);
	}
	else if (type == prop::file_size)
	{
		// Scaled from the double, not the int: a bare byte count above two billion overflowed the
		// int and matched small files instead. Clamped rather than wrapped at the top of the range.
		const auto scaled = [d](const double multiplier) -> uint64_t
		{
			const auto bytes = d * multiplier;
			if (!std::isfinite(bytes) || bytes <= 0.0) return 0;

			constexpr auto limit = static_cast<double>(std::numeric_limits<uint64_t>::max());
			// std::round, not core::round: that one answers an int32 and turned every size at or above
			// two gigabytes into a negative number, which then widened to an enormous unsigned one.
			return bytes >= limit ? std::numeric_limits<uint64_t>::max() : static_cast<uint64_t>(std::round(bytes));
		};

		constexpr auto kb = 1024.0;
		constexpr auto mb = kb * 1024.0;
		constexpr auto gb = mb * 1024.0;
		constexpr auto tb = gb * 1024.0;

		uint64_t size = 0;

		if (core::ends(part.term, "tb")) size = scaled(tb);
		else if (core::ends(part.term, "gb")) size = scaled(gb);
		else if (core::ends(part.term, "mb")) size = scaled(mb);
		else if (core::ends(part.term, "kb")) size = scaled(kb);
		else size = scaled(1.0);

		result = search_term(type, size, part.modifier);
	}
	else
	{
		switch (type->data_type)
		{
		case prop::data_type::int32: result = search_term(type, n, part.modifier); break;
		case prop::data_type::date: result = search_term(type, date.to_days(), part.modifier); break;
		case prop::data_type::float32: result = search_term(type, d, part.modifier); break;
		case prop::data_type::size: result = search_term(type, static_cast<uint64_t>(n), part.modifier); break;
		case prop::data_type::string: result = search_term(type, part.term, part.modifier); break;
		case prop::data_type::int_pair:
		{
			// "N" or "N/M" as format_xy writes a track or a disc, and "WxH" as
			// format_dimensions writes a size. Splitting on '/' alone read "1920x1080" as a bare
			// 1920, and compare_term treats a zero second component as "any" - so a saved
			// dimensions query came back matching every image of that width whatever its
			// height, which is broader than what the user asked for and than what was shown.
			const auto sep = part.term.find_first_of("/xX");
			const auto x = static_cast<int16_t>(core::to_int(part.term.substr(0, sep)));
			const auto y = sep == std::string_view::npos
			                   ? int16_t{0}
			                   : static_cast<int16_t>(core::to_int(part.term.substr(sep + 1)));
			result = search_term(type, xy16::make(x, y), part.modifier);
		}
		break;
		case prop::data_type::uint32: result = search_term(type, n, part.modifier); break;
		}
	}

	if (!result.is_empty())
	{
		// docs/faces.md#8-searching: typed unquoted, a person: term finds a name by the start of any of its words.
		if (result.type == search_term_type::value && result.key == prop::person && !part.literal)
			result.by_word_start = true;

		_terms.emplace_back(result);
	}
}

void df::related_info::load(const item_element_ptr& i)
{
	const auto md = i->metadata();

	path = i->path();
	name = i->name();
	size = i->file_size();
	file_created = i->file_created();
	ft = i->file_type();
	crc32c = i->crc32c();
	const auto duplicate_info = i->duplicates();
	group = duplicate_info.group;
	duplicate_grade = duplicate_info.grade;
	duplicate_crowded = duplicate_info.same_picture_crowded;

	if (md)
	{
		gps = md->coordinate;
		metadata_created = md->created();
		dimensions = md->dimensions();
		album = md->album;
		album_artist = md->album_artist;
		show = md->show;
		title = md->title;
		year = md->year;
		kind = md->kind;
		season = md->season;
		episode = md->episode;
		disk = md->disk;
		track = md->track;
	}

	is_loaded = true;
}

bool df::search_t::reads_faces() const
{
	return std::ranges::any_of(_terms, [](const search_term& t)
	{
		return t.type == search_term_type::face || t.type == search_term_type::face_found ||
		       t.type == search_term_type::text ||
		       ((t.type == search_term_type::value || t.type == search_term_type::has_type) && t.key == prop::person);
	});
}

bool df::search_t::needs_metadata() const
{
	// Every relation but the duplicate rules is read from indexed metadata, so a related search over
	// a folder selector has to have that metadata scanned before it can answer.
	if (has_related())
	{
		return true;
	}

	for (const auto& t : _terms)
	{
		if (t.needs_metadata())
		{
			return true;
		}
	}

	return false;
}

// docs/locations.md#location-search: name resolution happens once per search, on the search worker,
// never once per item.
void df::search_matcher::resolve_location_centres()
{
	for (const auto& t : _search.terms())
	{
		if (t.type != search_term_type::location || t.coord_val.is_valid() || t.text.empty())
		{
			continue;
		}

		if (_resolved_centres.contains(t.text)) continue;

		const auto resolved = _locations->find_by_name(t.text);

		if (resolved.position.is_valid())
		{
			_resolved_centres[t.text] = {resolved.position, resolved.id};
		}
	}
}

// docs/locations.md#item-locations: bounded attribution, memoized per ~1 km cell so a folder shot on one trip
// costs a single gazetteer read rather than one per photo.
df::search_matcher::attributed_location df::search_matcher::attributed(const gps_coordinate coord) const
{
	const attribution_cell cell(coord);
	const auto found = _attributed.find(cell);

	if (found != _attributed.end())
	{
		return found->second;
	}

	country_loc country;
	const auto resolved = _locations->find_attributed(coord, &country);

	attributed_location result;
	result.place = resolved.place.place;
	result.state = resolved.place.state;
	result.country = core::is_empty(country.name) ? resolved.place.country : country.name;
	result.attribution = resolved.attribution;
	if (resolved.attribution == location_attribution::at) result.enclosing_city = resolved.place.enclosing_city();

	if (_locations->is_index_loaded())
	{
		_attributed.emplace(cell, result);
	}

	return result;
}

bool df::search_matcher::can_contain(const search_presence_mask& available_presence) const
{
	return available_presence.contains_required(_required_presence);
}

struct compare_result
{
	bool match = false;
	int com = 0;
	core::cached val_matched = {};
};

static bool modifier_match(const compare_result cmp, const df::search_term_modifier& modifiers)
{
	if (modifiers.equals && cmp.com == 0 && cmp.match)
	{
		return true;
	}

	if (modifiers.greater_than && cmp.com < 0 && cmp.match)
	{
		return true;
	}

	if (modifiers.less_than && cmp.com > 0 && cmp.match)
	{
		return true;
	}

	if (!modifiers.greater_than && !modifiers.less_than && cmp.match)
	{
		return cmp.com == 0;
	}

	return false;
}

static compare_result compare_term(const df::search_term& term, const int rr)
{
	const auto ll = term.int_val;
	const auto res = ll < rr ? -1 : ll > rr ? 1 : 0;
	return {true, res};
}

static compare_result compare_file_size(const df::search_term& term, const uint64_t r)
{
	const auto ll = core::round_size(term.int64_val).total();
	const auto rr = core::round_size(r).total();

	const auto res = ll < rr ? -1 : ll > rr ? 1 : 0;
	return {true, res};
}

static compare_result compare_term(const df::search_term& term, const core::date_t r)
{
	if (!r.is_valid()) return {};

	const auto ll = static_cast<int>(term.int_val);
	const auto rr = static_cast<int>(r.to_days());
	const auto res = ll < rr ? -1 : ll > rr ? 1 : 0;
	return {true, res};
}

// Returns text unchanged when it is ASCII (already Unicode NFC); otherwise
// NFC-normalises it into 'buf' and returns a view of that. This lets Korean (and
// other) text that differs only in normalization form (precomposed NFC vs
// decomposed NFD jamo) match during search. The ASCII path is allocation-free, so
// only non-ASCII comparisons pay the cost. NOTE: applied only to search text
// matching - never to file-path comparisons, which must stay byte-exact.
static std::string_view nfc_view(const std::string_view text, std::string& buf)
{
	if (core::is_ascii(text)) return text;
	buf = platform::normalize_nfc(text);
	return buf;
}

// The query side was normalised once when the term was built.
static std::string_view nfc_query(const df::search_term& term)
{
	return term._nfc_text.empty() ? std::string_view(term.text) : std::string_view(term._nfc_text);
}

static compare_result compare_term(const df::search_term& term, const core::cached r)
{
	std::string rb;
	const auto q = nfc_query(term);
	const auto rr = nfc_view(r, rb);

	if (term._is_wildcard)
	{
		const auto cmp = core::wildcard_icmp(rr, q);
		return {cmp, 0, r};
	}

	const auto cmp = core::icmp(q, rr);
	return {cmp == 0, 0, r};
}

static compare_result compare_term(const df::search_term& term, const std::string_view r)
{
	std::string rb;
	const auto q = nfc_query(term);
	const auto rr = nfc_view(r, rb);
	const auto match = term._is_wildcard ? core::wildcard_icmp(rr, q) : core::icmp(q, rr) == 0;
	return {match, 0, match ? core::cache(r) : core::cached{}};
}

static compare_result compare_aperture(const df::search_term& term, const double f_number)
{
	auto ll = 0.0;
	auto rr = 0.0;

	if (term.key == prop::f_number)
	{
		ll = prop::closest_fstop(term.float_val);
	}

	if (f_number != 0.0)
	{
		rr = prop::closest_fstop(f_number);
	}

	if (core::equiv(ll, rr)) return {true, 0};
	const auto res = ll < rr ? -1 : ll > rr ? 1 : 0;
	return {true, res};
}

static double mp_round(const double mp)
{
	if (mp < 2.0)
	{
		return std::round(mp * 10.0) / 10.0;
	}

	return std::round(mp);
}

static compare_result compare_megapixels(const df::search_term& term, const int w, const int h)
{
	const auto ll = mp_round(term.float_val);
	const auto rr = mp_round(core::calc_mega_pixels(w, h));

	if (core::equiv(ll, rr)) return {true, 0};
	const auto res = ll < rr ? -1 : ll > rr ? 1 : 0;
	return {true, res};
}

static compare_result compare_term(const df::search_term& term, const double rr)
{
	const auto ll = term.float_val;
	const auto res = ll < rr ? -1 : ll > rr ? 1 : 0;
	return {true, res};
}

static compare_result compare_float32_term(const df::search_term& term, const float rr)
{
	const auto ll = static_cast<float>(term.float_val);
	const auto res = ll < rr ? -1 : ll > rr ? 1 : 0;
	return {true, res};
}

static compare_result compare_exposure_time(const df::search_term& term, const double r)
{
	const auto query = static_cast<float>(term.float_val);
	const double ll = query < 1.0f ? -1.0 / query : query;
	const double rr = r < 1.0 ? -1.0 / r : r;

	if (core::equiv(ll, rr, 0.00001)) return {true, 0};
	const auto res = ll > rr ? -1 : ll < rr ? 1 : 0;
	return {true, res};
}

// A rate typed whole - fps:30, fps:>=100 - asks for the rate it rounds to, which 29.97 and 30 both are; one typed
// with its fraction - fps:29.97 - asks for that rate, to the hundredth.
static compare_result compare_frame_rate(const df::search_term& term, const float r)
{
	const auto query = term.float_val;
	const auto whole = core::equiv(query, std::round(query));
	const auto ll = whole ? std::round(query) : std::round(query * 100.0) / 100.0;
	const auto rr = whole ? std::round(static_cast<double>(r)) : std::round(r * 100.0) / 100.0;

	if (core::equiv(ll, rr)) return {true, 0};
	return {true, ll < rr ? -1 : 1};
}

// hdr:hlg, hdr:pq, hdr:"gain map" - or hdr:gainmap, which is as likely to be typed.
static compare_result compare_hdr(const df::search_term& term, const prop::hdr_kind kind)
{
	const auto name = prop::format_hdr(kind);
	if (term._is_wildcard) return compare_term(term, name);

	const auto squeezed = [](const std::string_view text)
	{
		std::string result;
		for (const auto c : text)
		{
			if (c != ' ' && c != '-' && c != '_')
				result += static_cast<char>(core::to_lower(static_cast<unsigned char>(c)));
		}
		return result;
	};

	const auto match = !name.empty() && squeezed(term.text) == squeezed(name);
	return {match, 0, match ? core::cache(name) : core::cached{}};
}

static compare_result compare_term(const df::search_term& term, const core::xy8 r)
{
	const auto l = term.xy_val;

	int res = 0;
	if (l.x < r.x) res = -1;
	else if (l.x > r.x) res = 1;
	else if (l.y == 0) res = 0; // a bare "track:3" matches 3 of any total
	else if (l.y < r.y) res = -1;
	else if (l.y > r.y) res = 1;
	return {true, res};
}

static compare_result compare_term(const df::search_term& term, const core::xy16 r)
{
	const auto l = term.xy_val;

	int res = 0;
	if (l.x < r.x) res = -1;
	else if (l.x > r.x) res = 1;
	else if (l.y == 0) res = 0; // a bare "track:3" matches 3 of any total
	else if (l.y < r.y) res = -1;
	else if (l.y > r.y) res = 1;
	return {true, res};
}

// Whether a wildcard pattern matches the start of `text` - `*` standing for any run of characters, and whatever follows
// the pattern's end in the text taken in - or, `anywhere`, matches from any point of it. Characters compare as
// core::wildcard_icmp compares them. A word is found inside a value, so a wildcard is too: `bea*` finds what `beach`
// finds, in Long Beach as in beach.jpg.
static bool wildcard_finds(const std::string_view text_in, const std::string_view pattern_in, const bool anywhere)
{
	auto text = text_in.begin();
	auto pattern = pattern_in.begin();
	const auto text_end = text_in.end();
	const auto pattern_end = pattern_in.end();

	// Where to try again from when a '*' - or, anywhere, the start - has to take in one more character.
	auto star_pattern = pattern;
	auto star_text = text;
	auto seen_star = anywhere;

	while (pattern < pattern_end)
	{
		auto next_pattern = pattern;
		const auto p = core::normalize_for_compare(core::pop_utf8_char(next_pattern, pattern_end));

		if (p == '*')
		{
			pattern = next_pattern;
			star_pattern = next_pattern;
			star_text = text;
			seen_star = true;
			continue;
		}

		if (text < text_end)
		{
			auto next_text = text;
			const auto t = core::normalize_for_compare(core::pop_utf8_char(next_text, text_end));

			if (t == p)
			{
				text = next_text;
				pattern = next_pattern;
				continue;
			}
		}

		if (!seen_star || star_text >= text_end) return false;

		pattern = star_pattern;
		core::pop_utf8_char(star_text, text_end);
		text = star_text;
	}

	return true;
}

inline bool contains_term(const std::string_view text, const df::search_term& term)
{
	std::string tb;
	const auto q = nfc_query(term);
	const auto t = nfc_view(text, tb);

	if (term._is_wildcard)
	{
		return wildcard_finds(t, q, true);
	}

	return core::contains(t, q);
}

inline bool same_term(const std::string_view text, const df::search_term& term)
{
	std::string tb;
	const auto q = nfc_query(term);
	const auto t = nfc_view(text, tb);

	if (term._is_wildcard)
	{
		return core::wildcard_icmp(t, q);
	}

	return core::same(t, q);
}

// A character between the words of a name: a space, a hyphen, an apostrophe, a full stop. Every byte of a character
// beyond ASCII is part of a word.
static bool is_name_word_gap(const char c)
{
	const auto u = static_cast<unsigned char>(c);
	return u < 0x80 && !std::isalnum(u);
}

size_t df::find_name_word(const std::string_view name, const std::string_view query)
{
	if (query.empty()) return std::string_view::npos;

	for (size_t i = 0; i < name.size(); ++i)
	{
		if ((i == 0 || is_name_word_gap(name[i - 1])) && core::starts(name.substr(i), query)) return i;
	}

	return std::string_view::npos;
}

// docs/faces.md#8-searching: whether a term finds a person by this name. A person: wildcard is matched against the
// whole name; free text's, from the start of any of its words, as free text finds a name without one. Otherwise the
// name is found by the start of any of its words, or only whole.
static bool names_person(const df::search_term& term, const std::string_view name, const bool by_word_start)
{
	std::string nb;
	const auto q = nfc_query(term);
	const auto n = nfc_view(core::trim(name), nb);

	if (term._is_wildcard)
	{
		if (term.type != df::search_term_type::text) return core::wildcard_icmp(n, q);

		for (size_t i = 0; i < n.size(); ++i)
		{
			if ((i == 0 || is_name_word_gap(n[i - 1])) && wildcard_finds(n.substr(i), q, false)) return true;
		}

		return false;
	}

	return by_word_start ? df::find_name_word(n, q) != std::string_view::npos : core::icmp(q, n) == 0;
}

static uint64_t pack_dimensions(const prop::item_metadata& md)
{
	return static_cast<uint64_t>(md.width) << 16 | md.height;
}

// The metadata text fields a free-text term searches inside, in the order compare_text reports them.
static const df::text_contains_field text_contains_table[] = {
	{&prop::item_metadata::album, &prop::album},
	{&prop::item_metadata::audio_codec, &prop::audio_codec},
	{&prop::item_metadata::bitrate, &prop::bitrate},
	{&prop::item_metadata::camera_manufacturer, &prop::camera_manufacturer},
	{&prop::item_metadata::camera_model, &prop::camera_model},
	{&prop::item_metadata::comment, &prop::comment},
	{&prop::item_metadata::composer, &prop::composer},
	{&prop::item_metadata::copyright_creator, &prop::copyright_creator},
	{&prop::item_metadata::copyright_credit, &prop::copyright_credit},
	{&prop::item_metadata::copyright_notice, &prop::copyright_notice},
	{&prop::item_metadata::copyright_source, &prop::copyright_source},
	{&prop::item_metadata::copyright_url, &prop::copyright_url},
	{&prop::item_metadata::description, &prop::description},
	{&prop::item_metadata::encoder, &prop::encoder},
	{&prop::item_metadata::file_name, &prop::file_name},
	{&prop::item_metadata::genre, &prop::genre},
	{&prop::item_metadata::lens, &prop::lens},
	{&prop::item_metadata::location_place, &prop::location_place},
	{&prop::item_metadata::location_country, &prop::location_country},
	{&prop::item_metadata::location_state, &prop::location_state},
	{&prop::item_metadata::performer, &prop::performer},
	{&prop::item_metadata::pixel_format, &prop::pixel_format},
	{&prop::item_metadata::publisher, &prop::publisher},
	{&prop::item_metadata::show, &prop::show},
	{&prop::item_metadata::synopsis, &prop::synopsis},
	{&prop::item_metadata::title, &prop::title},
	{&prop::item_metadata::label, &prop::label},
	{&prop::item_metadata::video_codec, &prop::video_codec},
	{&prop::item_metadata::raw_file_name, &prop::raw_file_name},
	{&prop::item_metadata::system, &prop::system},
	{&prop::item_metadata::game, &prop::game},
	{&prop::item_metadata::color_profile, &prop::color_profile},
	{&prop::item_metadata::contents, &prop::contents},
};

// The numbers a free-text term matches whole, as they are displayed, in the order compare_text reports them.
static const df::text_format_field text_format_table[] = {
	// clang-format off
	{
		&prop::dimensions,
		[](const prop::item_metadata& md, file_type_ref) { return prop::format_dimensions(md.dimensions()); },
		[](const prop::item_metadata& md, file_type_ref) { return pack_dimensions(md); }
	},
	{
		&prop::dimensions,
		[](const prop::item_metadata& md, const file_type_ref ft) { return prop::format_pixels(md.dimensions(), ft); },
		[](const prop::item_metadata& md, const file_type_ref ft)
		{
			return pack_dimensions(md) |
				static_cast<uint64_t>(ft->has_trait(file_traits::av)) << 32 |
				static_cast<uint64_t>(ft->has_trait(file_traits::bitmap)) << 33;
		}
	},
	{
		&prop::exposure_time,
		[](const prop::item_metadata& md, file_type_ref) { return prop::format_exposure(md.exposure_time); },
		[](const prop::item_metadata& md, file_type_ref) { return uint64_t{std::bit_cast<uint32_t>(md.exposure_time)}; }
	},
	{
		&prop::f_number,
		[](const prop::item_metadata& md, file_type_ref) { return prop::format_f_num(md.f_number); },
		[](const prop::item_metadata& md, file_type_ref) { return uint64_t{std::bit_cast<uint32_t>(md.f_number)}; }
	},
	{
		&prop::focal_length,
		[](const prop::item_metadata& md, file_type_ref)
		{
			return prop::format_focal_length(md.focal_length, md.focal_length_35mm_equivalent);
		},
		[](const prop::item_metadata& md, file_type_ref)
		{
			return uint64_t{std::bit_cast<uint32_t>(md.focal_length)} |
				static_cast<uint64_t>(md.focal_length_35mm_equivalent) << 32;
		}
	},
	{
		&prop::duration,
		[](const prop::item_metadata& md, file_type_ref) { return prop::format_duration(md.duration); },
		[](const prop::item_metadata& md, file_type_ref) { return uint64_t{md.duration}; }
	},
	{
		&prop::iso_speed,
		[](const prop::item_metadata& md, file_type_ref) { return prop::format_iso(md.iso_speed); },
		[](const prop::item_metadata& md, file_type_ref) { return uint64_t{md.iso_speed}; }
	},
	{
		&prop::audio_channels,
		[](const prop::item_metadata& md, file_type_ref) { return prop::format_audio_channels(md.audio_channels); },
		[](const prop::item_metadata& md, file_type_ref) { return uint64_t{md.audio_channels}; }
	},
	{
		&prop::audio_sample_rate,
		[](const prop::item_metadata& md, file_type_ref) { return prop::format_audio_sample_rate(md.audio_sample_rate); },
		[](const prop::item_metadata& md, file_type_ref) { return uint64_t{md.audio_sample_rate}; }
	},
	{
		&prop::audio_sample_type,
		[](const prop::item_metadata& md, file_type_ref)
		{
			return prop::format_audio_sample_type(static_cast<prop::audio_sample_t>(md.audio_sample_type));
		},
		[](const prop::item_metadata& md, file_type_ref) { return uint64_t{md.audio_sample_type}; }
	},
	{
		&prop::year,
		[](const prop::item_metadata& md, file_type_ref) { return core::to_string(md.year); },
		[](const prop::item_metadata& md, file_type_ref) { return uint64_t{md.year}; }
	},
	{
		&prop::bit_depth,
		[](const prop::item_metadata& md, file_type_ref) { return prop::format_bit_depth(md.bit_depth); },
		[](const prop::item_metadata& md, file_type_ref) { return uint64_t{md.bit_depth}; }
	},
	{
		&prop::frame_rate,
		[](const prop::item_metadata& md, file_type_ref) { return prop::format_frame_rate(md.frame_rate); },
		[](const prop::item_metadata& md, file_type_ref) { return uint64_t{std::bit_cast<uint32_t>(md.frame_rate)}; }
	},
	{
		// "hdr" typed alone finds what is HDR, as "48kHz" finds what is sampled at it.
		&prop::hdr,
		[](const prop::item_metadata& md, file_type_ref) { return md.is_hdr() ? "HDR"s : std::string{}; },
		[](const prop::item_metadata& md, file_type_ref) { return uint64_t{md.is_hdr()}; }
	},
	// clang-format on
};

static bool split_on_separator(const char c)
{
	return core::is_separator(c);
}

static bool split_on_artist_separator(const char c)
{
	return core::is_artist_separator(c);
}

// The lists a free-text term matches one entry of exactly, in the order compare_text reports them. The people a
// picture names follow them, found by the start of a word of their name rather than whole.
static const df::text_split_field text_split_table[] = {
	{&prop::item_metadata::tags, &prop::tag, split_on_separator},
	{&prop::item_metadata::artist, &prop::artist, split_on_artist_separator},
	{&prop::item_metadata::album_artist, &prop::album_artist, split_on_artist_separator},
};

std::span<const df::text_contains_field> df::text_contains_fields()
{
	return text_contains_table;
}

std::span<const df::text_format_field> df::text_format_fields()
{
	return text_format_table;
}

std::span<const df::text_split_field> df::text_split_fields()
{
	return text_split_table;
}

bool df::text_term_contains(const search_term& term, const std::string_view value)
{
	return contains_term(value, term);
}

bool df::text_term_same(const search_term& term, const std::string_view value)
{
	return same_term(value, term);
}

bool df::text_term_equals_part(const search_term& term, const std::string_view part)
{
	return compare_term(term, part).match;
}

bool df::term_names_person(const search_term& term, const std::string_view name)
{
	return names_person(term, name, term.type == search_term_type::text || term.by_word_start);
}

std::vector<faces::time_span> df::face_spans_found(const search_t& search, const core::file_path path)
{
	const auto o = faces::active_overview();
	const auto store = o ? o->store : nullptr;
	const auto r = store ? store->find(path) : std::nullopt;
	if (!r) return {};

	const auto& run = store->run(*r);
	if (!run.video) return {};
	const auto run_seen = store->seen(*r);
	if (run_seen.size() != run.count) return {};

	// The faces the search finds the video by, as match_term finds it by them.
	std::vector<bool> found(run.count, false);
	for (const auto& term : search.terms())
	{
		if (!term.modifiers.positive) continue;

		if (term.type == search_term_type::face_found)
		{
			// docs/faces.md#62-marks: every face but those the user says are not faces.
			for (uint32_t i = 0; i < run.count; ++i)
				if (!o->is_not_a_face(run.first + i)) found[i] = true;
		}
		else if (term.type == search_term_type::face)
		{
			if (const auto named = faces::parse_face_term(term.text))
			{
				for (const auto like : faces::faces_named(*store, *named))
				{
					for (uint32_t i = 0; i < run.count; ++i)
						if (store->entry(run.first + i).has_hash &&
						    faces::similarity(*store, like, run.first + i) >= faces::defaults().similar)
							found[i] = true;
				}
			}
		}
		else if (term.type == search_term_type::text || term.key == prop::person)
		{
			const auto any = term.type == search_term_type::has_type;
			if (term.type != search_term_type::text && term.type != search_term_type::value && !any) continue;

			for (uint32_t i = 0; i < run.count; ++i)
			{
				const auto face = run.first + i;
				const auto* const person = o->person_of_face(face);
				const auto* const member = o->member_of_face(face);
				if (!person || !member || person->name.empty()) continue;
				const auto held = faces::is_held(member->kind);
				if ((any || term.confirmed_person) && !held) continue;
				if (any || term_names_person(term, person->name)) found[i] = true;
			}
		}
	}

	// In order along the timeline, and those that touch or overlap made one.
	std::vector<faces::time_span> spans;
	for (uint32_t i = 0; i < run.count; ++i)
		if (found[i]) spans.insert(spans.end(), run_seen[i].begin(), run_seen[i].end());
	std::ranges::sort(spans, [](const faces::time_span& a, const faces::time_span& b) { return a.start < b.start; });

	std::vector<faces::time_span> result;
	for (const auto& s : spans)
	{
		if (!result.empty() && s.start <= result.back().end) result.back().end = std::max(result.back().end, s.end);
		else result.push_back(s);
	}
	return result;
}

std::string df::search_fold_key(const std::string_view text)
{
	std::string buf;
	const auto normalized = nfc_view(text, buf);
	std::string result;
	result.reserve(normalized.size() * 4);

	auto p = normalized.begin();
	const auto end = normalized.end();

	while (p < end)
	{
		const auto c = static_cast<uint32_t>(core::to_lower(core::pop_utf8_char(p, end)));
		result.push_back(static_cast<char>(c & 0xff));
		result.push_back(static_cast<char>(c >> 8 & 0xff));
		result.push_back(static_cast<char>(c >> 16 & 0xff));
		result.push_back(static_cast<char>(c >> 24 & 0xff));
	}

	return result;
}

df::search_result compare_text(const df::search_term& term, const df::index_file_item& file,
                               const prop::item_metadata* const md)
{
	if (contains_term(file.name, term)) return {df::search_result_type::match_prop, prop::file_name};
	if (same_term(platform::format_size(file.size), term)) return {df::search_result_type::match_prop, prop::file_size};

	if (md)
	{
		for (const auto& field : text_contains_table)
		{
			if (contains_term(md->*field.member, term)) return {df::search_result_type::match_prop, field.key};
		}

		for (const auto& field : text_format_table)
		{
			if (same_term(field.format(*md, file.ft), term)) return {df::search_result_type::match_prop, field.key};
		}

		compare_result comp_result;

		auto cmp = [&comp_result, &term](const std::string_view part)
		{
			if (!comp_result.match)
			{
				comp_result = compare_term(term, part);
			}
		};

		for (const auto& field : text_split_table)
		{
			const auto value = md->*field.member;
			if (!is_empty(value)) split2(value, true, cmp, field.separator);

			if (comp_result.match)
			{
				return {df::search_result_type::match_prop, field.key, comp_result.val_matched};
			}
		}
	}

	return {df::search_result_type::no_match};
}

static compare_result compare_val(const df::search_term& term, const df::index_file_item& file,
                                  const prop::item_metadata* const md)
{
	auto&& t = term.key;

	if (t == prop::modified && !prop::is_null(file.file_modified)) return compare_term(term, file.file_modified);
	if (t == prop::file_size && !file.size.is_empty()) return compare_file_size(term, file.size.to_int64());

	if (md)
	{
		if (term.key == prop::tag || term.key == prop::artist || term.key == prop::album_artist ||
		    term.key == prop::genre || term.key == prop::contents)
		{
			compare_result comp_result;
			auto cmp = [&comp_result, &term](const std::string_view part)
			{
				if (!comp_result.match)
				{
					comp_result = compare_term(term, core::trim(part));
				}
			};

			if (term.key == prop::tag) split2(md->tags, true, cmp);
			else if (term.key == prop::artist) split2(md->artist, true, cmp, core::is_artist_separator);
			else if (term.key == prop::album_artist) split2(md->album_artist, true, cmp, core::is_artist_separator);
			else if (term.key == prop::genre) split2(md->genre, true, cmp, core::is_genre_separator);
			// One name a line: `contents:"BOULDER DASH"` asks for a disk holding a file of that name.
			else split2(md->contents, true, cmp, [](const char c) { return c == '\n'; });

			return comp_result;
		}

		if (t == prop::title && !prop::is_null(md->title)) return compare_term(term, md->title);
		if (t == prop::description && !prop::is_null(md->description)) return compare_term(term, md->description);
		if (t == prop::comment && !prop::is_null(md->comment)) return compare_term(term, md->comment);
		if (t == prop::synopsis && !prop::is_null(md->synopsis)) return compare_term(term, md->synopsis);
		if (t == prop::composer && !prop::is_null(md->composer)) return compare_term(term, md->composer);
		if (t == prop::encoder && !prop::is_null(md->encoder)) return compare_term(term, md->encoder);
		if (t == prop::publisher && !prop::is_null(md->publisher)) return compare_term(term, md->publisher);
		if (t == prop::performer && !prop::is_null(md->performer)) return compare_term(term, md->performer);
		if (t == prop::copyright_credit && !prop::is_null(md->copyright_credit))
			return compare_term(term, md->copyright_credit);
		if (t == prop::copyright_notice && !prop::is_null(md->copyright_notice))
			return compare_term(term, md->copyright_notice);
		if (t == prop::copyright_creator && !prop::is_null(md->copyright_creator))
			return compare_term(term, md->copyright_creator);
		if (t == prop::copyright_source && !prop::is_null(md->copyright_source))
			return compare_term(term, md->copyright_source);
		if (t == prop::copyright_url && !prop::is_null(md->copyright_url)) return compare_term(term, md->copyright_url);
		if (t == prop::file_name && !prop::is_null(md->file_name)) return compare_term(term, md->file_name);
		if (t == prop::raw_file_name && !prop::is_null(md->raw_file_name)) return compare_term(term, md->raw_file_name);
		if (t == prop::pixel_format && !prop::is_null(md->pixel_format)) return compare_term(term, md->pixel_format);
		if (t == prop::bitrate && !prop::is_null(md->bitrate)) return compare_term(term, md->bitrate);
		if (t == prop::orientation) return compare_term(term, static_cast<int>(md->orientation));
		if (t == prop::dimensions) return compare_term(term, core::xy16::make(md->width, md->height));
		if (t == prop::megapixels) return compare_megapixels(term, md->width, md->height);
		if (t == prop::year && !prop::is_null(md->year)) return compare_term(term, md->year);
		if (t == prop::rating && !prop::is_null(md->rating)) return compare_term(term, md->rating);
		if (t == prop::season && !prop::is_null(md->season)) return compare_term(term, md->season);
		if (t == prop::episode && !prop::is_null(md->episode)) return compare_term(term, md->episode);
		if (t == prop::disk_num && !prop::is_null(md->disk)) return compare_term(term, md->disk);
		if (t == prop::track_num && !prop::is_null(md->track)) return compare_term(term, md->track);
		if (t == prop::duration && !prop::is_null(md->duration)) return compare_term(term, md->duration);
		if (t == prop::created_utc && !prop::is_null(md->dates.created()))
			return compare_term(term, md->dates.created());
		if (t == prop::created_exif && !prop::is_null(md->dates.original()))
			return compare_term(term, md->dates.original());
		if (t == prop::exposure_time && !prop::is_null(md->exposure_time))
			return compare_exposure_time(term, md->exposure_time);
		if (t == prop::f_number && !prop::is_null(md->f_number)) return compare_aperture(term, md->f_number);
		if (t == prop::focal_length && !prop::is_null(md->focal_length))
			return compare_float32_term(term, md->focal_length);
		if (t == prop::focal_length_35mm_equivalent && !prop::is_null(md->focal_length_35mm_equivalent))
			return compare_term(term, md->focal_length_35mm_equivalent);
		if (t == prop::iso_speed && !prop::is_null(md->iso_speed)) return compare_term(term, md->iso_speed);
		if (t == prop::latitude && md->coordinate.is_valid()) return compare_term(term, md->coordinate.latitude());
		if (t == prop::longitude && md->coordinate.is_valid()) return compare_term(term, md->coordinate.longitude());
		if (t == prop::location_country && !prop::is_null(md->location_country))
			return compare_term(term, md->location_country);
		if (t == prop::location_state && !prop::is_null(md->location_state))
			return compare_term(term, md->location_state);
		if (t == prop::location_place && !prop::is_null(md->location_place))
			return compare_term(term, md->location_place);
		if (t == prop::camera_manufacturer && !prop::is_null(md->camera_manufacturer))
			return compare_term(term, md->camera_manufacturer);
		if (t == prop::camera_model && !prop::is_null(md->camera_model)) return compare_term(term, md->camera_model);
		if (t == prop::lens && !prop::is_null(md->lens)) return compare_term(term, md->lens);
		if (t == prop::video_codec && !prop::is_null(md->video_codec)) return compare_term(term, md->video_codec);
		if (t == prop::audio_sample_type && !prop::is_null(md->audio_sample_type))
			return compare_term(term, md->audio_sample_type);
		if (t == prop::audio_sample_rate && !prop::is_null(md->audio_sample_rate))
			return compare_term(term, static_cast<int>(md->audio_sample_rate));
		if (t == prop::audio_channels && !prop::is_null(md->audio_channels))
			return compare_term(term, md->audio_channels);
		if (t == prop::audio_codec && !prop::is_null(md->audio_codec)) return compare_term(term, md->audio_codec);
		if (t == prop::album_artist && !prop::is_null(md->album_artist)) return compare_term(term, md->album_artist);
		if (t == prop::artist && !prop::is_null(md->artist)) return compare_term(term, md->artist);
		if (t == prop::album && !prop::is_null(md->album)) return compare_term(term, md->album);
		if (t == prop::show && !prop::is_null(md->show)) return compare_term(term, md->show);
		if (t == prop::game && !prop::is_null(md->game)) return compare_term(term, md->game);
		if (t == prop::system && !prop::is_null(md->system)) return compare_term(term, md->system);
		if (t == prop::label && !prop::is_null(md->label)) return compare_term(term, md->label);
		if (t == prop::doc_id && !prop::is_null(md->doc_id)) return compare_term(term, md->doc_id);
		if (t == prop::color_profile && !prop::is_null(md->color_profile)) return compare_term(term, md->color_profile);
		if (t == prop::hdr && md->is_hdr()) return compare_hdr(term, md->hdr);
		if (t == prop::bit_depth && md->bit_depth != 0) return compare_term(term, static_cast<int>(md->bit_depth));
		if (t == prop::frame_rate && md->frame_rate > 0.0f) return compare_frame_rate(term, md->frame_rate);
	}

	return {};
}

static bool has_type(const prop::key_ref t, const df::index_file_item& file, const prop::item_metadata* const md)
{
	if (t == prop::modified) return !prop::is_null(file.file_modified);
	if (t == prop::file_size) return !file.size.is_empty();

	if (md)
	{
		if (t == prop::title) return !prop::is_null(md->title);
		if (t == prop::description) return !prop::is_null(md->description);
		if (t == prop::comment) return !prop::is_null(md->comment);
		if (t == prop::synopsis) return !prop::is_null(md->synopsis);
		if (t == prop::composer) return !prop::is_null(md->composer);
		if (t == prop::encoder) return !prop::is_null(md->encoder);
		if (t == prop::publisher) return !prop::is_null(md->publisher);
		if (t == prop::performer) return !prop::is_null(md->performer);
		if (t == prop::genre) return !prop::is_null(md->genre);
		if (t == prop::copyright_credit) return !prop::is_null(md->copyright_credit);
		if (t == prop::copyright_notice) return !prop::is_null(md->copyright_notice);
		if (t == prop::copyright_creator) return !prop::is_null(md->copyright_creator);
		if (t == prop::copyright_source) return !prop::is_null(md->copyright_source);
		if (t == prop::copyright_url) return !prop::is_null(md->copyright_url);
		if (t == prop::file_name) return !prop::is_null(md->file_name);
		if (t == prop::raw_file_name) return !prop::is_null(md->raw_file_name);
		if (t == prop::pixel_format) return !prop::is_null(md->pixel_format);
		if (t == prop::bitrate) return !prop::is_null(md->bitrate);
		// top_left is the default and none means nothing was recorded, so neither is an orientation
		// anyone asked for. This is the same test the packer and the presence bit apply.
		if (t == prop::orientation)
			return md->orientation != core::orientation::top_left && md->orientation != core::orientation::none;
		if (t == prop::dimensions) return !prop::is_null(md->width);
		if (t == prop::megapixels) return !prop::is_null(md->width);
		if (t == prop::year) return !prop::is_null(md->year);
		if (t == prop::rating) return !prop::is_null(md->rating);
		if (t == prop::season) return !prop::is_null(md->season);
		if (t == prop::episode) return !prop::is_null(md->episode);
		if (t == prop::disk_num) return !prop::is_null(md->disk);
		if (t == prop::track_num) return !prop::is_null(md->track);
		if (t == prop::duration) return !prop::is_null(md->duration);
		if (t == prop::created_utc) return !prop::is_null(md->dates.created());
		if (t == prop::created_exif) return !prop::is_null(md->dates.original());
		if (t == prop::exposure_time) return !prop::is_null(md->exposure_time);
		if (t == prop::f_number) return !prop::is_null(md->f_number);
		if (t == prop::focal_length) return !prop::is_null(md->focal_length);
		if (t == prop::focal_length_35mm_equivalent) return !prop::is_null(md->focal_length_35mm_equivalent);
		if (t == prop::iso_speed) return !prop::is_null(md->iso_speed);
		if (t == prop::latitude) return md->coordinate.is_valid();
		if (t == prop::longitude) return md->coordinate.is_valid();
		if (t == prop::location_country) return !prop::is_null(md->location_country);
		if (t == prop::location_state) return !prop::is_null(md->location_state);
		if (t == prop::location_place) return !prop::is_null(md->location_place);
		if (t == prop::camera_manufacturer) return !prop::is_null(md->camera_manufacturer);
		if (t == prop::camera_model) return !prop::is_null(md->camera_model);
		if (t == prop::lens) return !prop::is_null(md->lens);
		if (t == prop::video_codec) return !prop::is_null(md->video_codec);
		if (t == prop::audio_sample_rate) return !prop::is_null(md->audio_sample_rate);
		if (t == prop::audio_sample_type) return !prop::is_null(md->audio_sample_type);
		if (t == prop::audio_channels) return md->audio_channels != 0;
		if (t == prop::audio_codec) return !prop::is_null(md->audio_codec);
		if (t == prop::altitude) return md->altitude != 0.0f;
		if (t == prop::gps_speed) return md->gps_speed != 0.0f;
		if (t == prop::doc_id) return !prop::is_null(md->doc_id);
		if (t == prop::album_artist) return !prop::is_null(md->album_artist);
		if (t == prop::artist) return !prop::is_null(md->artist);
		if (t == prop::album) return !prop::is_null(md->album);
		if (t == prop::show) return !prop::is_null(md->show);
		if (t == prop::game) return !prop::is_null(md->game);
		if (t == prop::system) return !prop::is_null(md->system);
		if (t == prop::tag) return !prop::is_null(md->tags);
		if (t == prop::person) return !prop::is_null(md->people);
		if (t == prop::label) return !prop::is_null(md->label);
		if (t == prop::color_profile) return !prop::is_null(md->color_profile);
		if (t == prop::contents) return !prop::is_null(md->contents);
		if (t == prop::hdr) return md->is_hdr();
		if (t == prop::bit_depth) return md->bit_depth != 0;
		if (t == prop::frame_rate) return md->frame_rate > 0.0f;
	}

	return false;
}

static bool is_date_match(const df::date_parts& term, const core::date_t d, const df::search_term_modifier& modifiers,
                          const uint32_t now_days)
{
	if (!d.is_valid()) return false;

	if (term.age != 0)
	{
		const auto then = d.to_days();
		const auto age = static_cast<int>(now_days) - static_cast<int>(then);
		return age <= term.age;
	}

	const auto parts = d.date();

	if (term.occasion != df::occasion_type::none)
	{
		// An occasion has days but no order, so only a term asking for equality - alone or with `=` - finds them.
		if ((modifiers.greater_than || modifiers.less_than) && !modifiers.equals) return false;
		return (term.year == 0 || term.year == parts.year) && df::is_occasion_day(term.occasion, parts);
	}

	int term_total = 0;
	int date_total = 0;

	if (term.year != 0)
	{
		term_total += term.year * 12 * 31;
		date_total += parts.year * 12 * 31;
	}

	if (term.month != 0)
	{
		term_total += term.month * 31;
		date_total += parts.month * 31;
	}

	if (term.day != 0)
	{
		term_total += term.day;
		date_total += parts.day;
	}

	const auto cc = term_total - date_total;
	const auto can_match = term_total != 0 && date_total != 0;

	if (can_match)
	{
		if (modifiers.equals && cc == 0)
		{
			return true;
		}

		if (modifiers.greater_than && cc < 0)
		{
			return true;
		}

		if (modifiers.less_than && cc > 0)
		{
			return true;
		}

		if (!modifiers.greater_than && !modifiers.less_than)
		{
			return cc == 0;
		}
	}

	return false;
}

// A header is only clickable if the matcher answers the key it was drawn from, so each key is reproduced
// here whole - mirroring one rung of one of them is #184 again on whichever order the missing rung belongs
// to. Each stamp is converted the way the group key converts it; a UTC stamp against a local key misses
// by a day.
df::date_term_keys df::date_term_keys_of(const date_parts_prop target, const index_file_item& file,
                                         const prop::item_metadata* const md)
{
	date_term_keys result;
	const bool is_any = target == date_parts_prop::any;

	if (target == date_parts_prop::original || target == date_parts_prop::created || is_any)
	{
		const auto file_stamp = platform::utc_to_local(file.file_created);

		if (target == date_parts_prop::original || is_any)
		{
			const auto resolved = md ? md->created() : date_t::null;
			result.original = resolved.is_valid() ? resolved : file_stamp;
		}

		if (target == date_parts_prop::created || is_any)
		{
			const auto created = md ? md->dates.created() : date_t::null;
			result.created = created.is_valid() ? created : file_stamp;
		}
	}

	if (target == date_parts_prop::modified || is_any)
	{
		result.modified = platform::utc_to_local(file.file_modified.load());
	}

	return result;
}

static bool is_date_match(const df::search_term& term, const df::index_file_item& file,
                          const prop::item_metadata* const md, const uint32_t now_days)
{
	const auto target = term.date_val.target;
	const auto keys = df::date_term_keys_of(target, file, md);

	return df::date_term_found(target, keys.original, keys.created, keys.modified,
	                           [&term, now_days](const core::date_t key)
	{ return is_date_match(term.date_val, key, term.modifiers, now_days); });
}

bool df::search_matcher::date_key_matches(const search_term& term, const date_t key) const
{
	return is_date_match(term.date_val, key, term.modifiers, _now_days);
}

bool df::search_t::is_match(const prop::key& key, const date_t date) const
{
	auto date_term_count = 0;
	auto date_term_match = 0;

	for (const auto& term : _terms)
	{
		if (term.is_date())
		{
			static constexpr search_term_modifier mod;
			const auto now_days = core::utc_now().to_days();

			date_term_count += 1;

			if (term.date_val.target == date_parts_prop::original && key == prop::created_exif)
			{
				if (is_date_match(term.date_val, date, mod, now_days)) ++date_term_match;
			}
			else if (term.date_val.target == date_parts_prop::created && key == prop::created_utc)
			{
				if (is_date_match(term.date_val, date, mod, now_days)) ++date_term_match;
			}
			else if (term.date_val.target == date_parts_prop::modified && key == prop::modified)
			{
				if (is_date_match(term.date_val, date, mod, now_days)) ++date_term_match;
			}
			else if (term.date_val.target == date_parts_prop::any)
			{
				if (is_date_match(term.date_val, date, mod, now_days)) ++date_term_match;
			}
		}
	}

	return date_term_match > 0 && date_term_match >= date_term_count;
}

bool df::search_t::is_match(const prop::key& key, const int val) const
{
	auto term_count = 0;
	auto term_match = 0;

	for (const auto& term : _terms)
	{
		if (term.is_int())
		{
			term_count += 1;

			if (term.key == key)
			{
				const auto cmp = compare_term(term, val);
				const bool match_value = modifier_match(cmp, term.modifiers);
				if (match_value == term.modifiers.positive) ++term_match;
			}
		}
	}

	return term_match > 0 && term_match >= term_count;
}

static bool eq_ext(std::string_view ext1, std::string_view ext2)
{
	if (!ext1.empty() && ext1[0] == '.') ext1 = ext1.substr(1);
	if (!ext2.empty() && ext2[0] == '.') ext2 = ext2.substr(1);
	return core::icmp(ext1, ext2) == 0;
}

bool df::has_feature(const item_feature feature, const file_type_ref ft, const prop::item_metadata* const md)
{
	if (feature == item_feature::raw) return ft && ft->has_trait(file_traits::raw);
	if (!md) return false;

	switch (feature)
	{
	case item_feature::hdr: return md->is_hdr();
	case item_feature::animated: return md->is_animated();
	case item_feature::transparent: return md->has_alpha();
	case item_feature::slow_motion: return md->frame_rate >= 100.0f;
	default: break;
	}

	// The shape as the picture is shown, so a photo held upright is a portrait whatever its sensor recorded.
	const auto shown = md->displayed_dimensions();
	if (shown.cx <= 0 || shown.cy <= 0) return false;

	const auto longer = static_cast<int64_t>(std::max(shown.cx, shown.cy));
	const auto shorter = static_cast<int64_t>(std::min(shown.cx, shown.cy));
	// Within 3% of square, as aspect ratio grouping counts one.
	const auto is_square = longer * 100 <= shorter * 103;

	switch (feature)
	{
	case item_feature::square: return is_square;
	case item_feature::portrait: return !is_square && shown.cy > shown.cx;
	case item_feature::landscape: return !is_square && shown.cx > shown.cy;
	case item_feature::wide: return shown.cx >= static_cast<int64_t>(shown.cy) * 2;
	default: return false;
	}
}

// docs/locations.md#location-search: a completion commits the gazetteer's qualified name, which drops the region
// for a place qualified to its country, so "London, United Kingdom" has to match an item the index
// knows as London / England / United Kingdom. Every part must name one of the three fields, which
// is what still keeps "London, Ontario" off a London, England item.
static bool matches_qualified_name(const std::string_view query, const core::cached place, const core::cached state,
                                   const core::cached country)
{
	if (query.empty()) return false;

	const auto names_a_field = [place, state, country](const std::string_view part)
	{
		return (!core::is_empty(place) && core::icmp(part, place.sv()) == 0) ||
		       (!core::is_empty(state) && core::icmp(part, state.sv()) == 0) ||
		       (!core::is_empty(country) && core::icmp(part, country.sv()) == 0);
	};

	size_t pos = 0;

	while (true)
	{
		const auto comma = query.find(',', pos);
		const auto end = comma == std::string_view::npos ? query.size() : comma;
		const auto part = core::trim(query.substr(pos, end - pos));

		if (part.empty() || !names_a_field(part)) return false;
		if (comma == std::string_view::npos) return true;
		pos = comma + 1;
	}
}

df::drive_labels_t df::labelled_drives(const platform::drives& drives)
{
	drive_labels_t result;

	for (const auto& d : drives)
	{
		if (!d.name.empty() && !core::is_empty(d.vol_name)) result.emplace_back(d.name, core::cache(d.vol_name));
	}

	std::ranges::stable_sort(result, [](const auto& left, const auto& right)
	{ return left.first.size() > right.first.size(); });
	return result;
}

bool df::match_volume_label(const std::string_view folder_name, const drive_labels_t& drive_labels,
                            const search_term& term)
{
	const auto drive = std::ranges::find_if(drive_labels, [folder_name](const auto& labelled)
	{ return core::folder_contains(labelled.first, folder_name); });

	return drive != drive_labels.end() && same_term(drive->second.sv(), term);
}

df::search_result df::search_matcher::match_term(const core::cached folder_name, const index_file_item& file,
                                                 const search_term& term) const
{
	const auto md = file.metadata.load();
	return match_term(folder_name, file, md.get(), term);
}

std::span<const faces::picture_person> df::search_matcher::face_people_of(const core::cached folder_name,
                                                                          const core::cached name) const
{
	// Most searches run with face search off or nobody named, and pay nothing for a path they would not find.
	if (!_face_people || _face_people->picture_people.empty()) return {};
	const auto found = _face_people->picture_people.find(core::file_path(core::folder_path(folder_name), name));
	if (found == _face_people->picture_people.end()) return {};
	return found->second;
}

std::string_view df::search_matcher::canonical_person(const std::string_view name) const
{
	if (_face_roster) return _face_roster->canonical_name(name);
	return _face_people && _face_people->roster ? _face_people->roster->canonical_name(name) : name;
}

bool df::search_matcher::file_name_allowed(const core::cached folder, const core::cached file,
                                           const std::string_view person) const
{
	return !_face_people || _face_people->contradicted.empty() ||
	       !_face_people->file_name_contradicted(core::file_path(core::folder_path(folder), file), person);
}

core::cached df::search_matcher::matching_person(const core::cached folder, const core::cached file,
                                                 const prop::item_metadata* const md, const search_term& term) const
{
	const auto any = term.type == search_term_type::has_type;
	if (md && !is_empty(md->people))
	{
		core::cached found;
		split2(md->people, true, [&](const std::string_view part)
		{
			const auto raw = core::trim(part);
			const auto name = canonical_person(raw);
			if (found.is_empty() && !name.empty() && (any || term_names_person(term, name)) &&
			    file_name_allowed(folder, file, raw))
				found = core::cache(name);
		});
		if (!found.is_empty()) return found;
	}
	for (const auto& p : face_people_of(folder, file))
	{
		if ((any || term.confirmed_person) && !p.confirmed) continue;
		const auto& name = _face_people->people[p.person].name;
		if (any || term_names_person(term, name)) return core::cache(name);
	}
	return {};
}

void df::search_matcher::for_each_face_named(const search_term& term, const core::cancel_token& token,
                                             const std::function<void(core::file_path)>& found) const
{
	if (!_face_people || _face_people->picture_people.empty()) return;

	// The people first: most terms name nobody, and then no picture is read.
	std::vector<bool> wanted;
	wanted.reserve(_face_people->people.size());
	for (const auto& p : _face_people->people) wanted.push_back(!p.name.empty() && term_names_person(term, p.name));
	if (std::ranges::find(wanted, true) == wanted.end()) return;

	for (const auto& [path, names] : _face_people->picture_people)
	{
		if (token.is_cancelled()) return;
		if (std::ranges::any_of(names, [&](const faces::picture_person& p)
		{ return wanted[p.person] && (!term.confirmed_person || p.confirmed); }))
			found(path);
	}
}

bool df::search_matcher::text_term_matches_folder(const search_term& term, const core::cached folder_name) const
{
	return can_match_folder && core::contains(term.text, "**") && core::wildcard_icmp(folder_name.sv(), term.text);
}

bool df::folder_term_holds(const search_term& term, const core::cached folder_name, const core::cached name)
{
	const auto& folder = term.folder_val;
	const auto root = folder.folder().text();
	const auto in_folder = folder.is_recursive() ? core::folder_contains(root.sv(), folder_name.sv())
	                                             : core::compare_path_text(root, folder_name) == 0;

	return in_folder && (!folder.has_wildcard() || core::wildcard_icmp(name.sv(), folder.wildcard()));
}

bool df::search_matcher::leaves_out_tree(const core::cached folder_name) const
{
	const auto& terms = _search.terms();

	// Under an OR, or inside a group, another term can still find what the folder holds.
	const auto all_must_hold = std::ranges::none_of(terms, [](const search_term& t)
	{
		return t.modifiers.logical_op == search_term_modifier_bool::m_or || t.modifiers.begin_group != 0 ||
		       t.modifiers.end_group != 0;
	});

	return all_must_hold && std::ranges::any_of(terms, [folder_name](const search_term& t)
	{
		const auto& folder = t.folder_val;
		return t.type == search_term_type::folder && !t.modifiers.positive && folder.is_recursive() &&
		       !folder.has_wildcard() && core::folder_contains(folder.folder().text().sv(), folder_name.sv());
	});
}

df::search_result df::search_matcher::match_term(const core::cached folder_name, const index_file_item& file,
                                                 const prop::item_metadata* const md, const search_term& term) const
{
	search_result result;

	if (term.type == search_term_type::media_type)
	{
		const bool match_file_group = term.fg_val == file.ft->group;

		if (match_file_group == term.modifiers.positive)
		{
			result.type = search_result_type::match_file_group;
		}
	}
	else if (term.type == search_term_type::extension)
	{
		const auto name = file.name.sv();
		const auto extension_pos = find_ext(name);
		const auto ext = name.substr(extension_pos);
		const bool match_ext = eq_ext(term.text, ext);

		if (match_ext == term.modifiers.positive)
		{
			result.type = search_result_type::match_ext;
		}
	}
	else if (term.type == search_term_type::volume)
	{
		const bool match_vol = match_volume_label(folder_name.sv(), _drive_labels, term);

		if (match_vol == term.modifiers.positive)
		{
			result.type = search_result_type::match_volume;
		}
	}
	else if (term.type == search_term_type::folder)
	{
		if (folder_term_holds(term, folder_name, file.name) == term.modifiers.positive)
		{
			result.type = search_result_type::match_folder;
		}
	}
	else if (term.type == search_term_type::area)
	{
		const auto match_area = term.location_cell_span > 0 && md && md->has_gps() &&
		                        map_location_area{.cell = term.location_cell, .cell_span = term.location_cell_span}
		                            .contains(location_heat_map::calc_map_loc(md->coordinate));

		if (match_area == term.modifiers.positive)
		{
			result.type = search_result_type::match_location;
		}
	}
	else if (term.type == search_term_type::has_location)
	{
		// docs/locations.md#location-search: no location can be determined at all, which is distinct
		// from `without:place` asking whether the stored field is populated.
		const bool has_location = md && (md->coordinate.is_valid() || !core::is_empty(md->location_place) ||
		                                 !core::is_empty(md->location_state) || !core::is_empty(md->location_country));

		if (has_location == term.modifiers.positive)
		{
			result.type = search_result_type::match_location;
		}
	}
	else if (term.type == search_term_type::location)
	{
		auto match_location = false;
		if (term.coord_val.is_valid())
		{
			// The radius is inclusive, so a chip may promise exactly the distance of its furthest
			// item without that item falling outside the search the chip runs.
			match_location = md && md->has_gps() &&
			                 term.coord_val.distance_in_kilometers(md->coordinate) <= term.float_val;
		}
		else if (term.float_val > 0.0)
		{
			// Radius match: an item without coordinates can never satisfy one, even when its
			// stored text names the place (docs/locations.md#location-search).
			const auto centre = resolved_centre(term.text);
			match_location = centre.is_valid() && md && md->has_gps() &&
			                 centre.distance_in_kilometers(md->coordinate) <= term.float_val;
		}
		else if (md)
		{
			// Stored text wins; the gazetteer only fills gaps, and only when the item has coordinates.
			auto place = md->location_place;
			auto state = md->location_state;
			auto country_name = md->location_country;

			// docs/locations.md#item-locations: bounded attribution, so a mid-ocean item is never matched
			// by the name of a city it is nowhere near. Remote still yields its country.
			if (_locations && md->coordinate.is_valid() &&
			    (core::is_empty(place) || core::is_empty(state) || core::is_empty(country_name)))
			{
				const auto resolved = attributed(md->coordinate);

				if (core::is_empty(place)) place = resolved.place;
				if (core::is_empty(state)) state = resolved.state;
				if (core::is_empty(country_name)) country_name = resolved.country;
			}

			const auto equals = [&term](const core::cached value)
			{
				return !core::is_empty(value) && core::icmp(term.text, value.sv()) == 0;
			};

			switch (term.level)
			{
			case location_level::place: match_location = equals(place); break;
			case location_level::state: match_location = equals(state); break;
			case location_level::country: match_location = equals(country_name); break;
			default: match_location = matches_qualified_name(term.text, place, state, country_name); break;
			}

			if (!match_location && _locations && term.level != location_level::state &&
			    term.level != location_level::country)
			{
				const auto wanted = resolved_place_id(term.text);
				if (wanted)
					match_location = (md->has_gps() && attributed(md->coordinate).enclosing_city == wanted) ||
					                 _gps_names.parent_of(*_locations, md->location_place, md->location_state,
					                                      md->location_country) == wanted;
			}
		}

		if (match_location == term.modifiers.positive)
		{
			result.type = search_result_type::match_location;
		}
	}
	else if (term.type == search_term_type::duplicate)
	{
		const auto duplicates = file.duplicates.load();
		auto has_dups = duplicates.count > 1;

		// A folder's copies: the sets the index found with a member in it or a folder below it.
		if (!term.text.empty())
		{
			const auto found = _copy_groups.find(term.text);
			has_dups = has_dups && found != _copy_groups.end() && found->second.contains(duplicates.group);
		}

		if (has_dups == term.modifiers.positive)
		{
			result.type = search_result_type::similar;
		}
	}
	else if (term.type == search_term_type::remote)
	{
		// docs/locations.md#item-locations: nothing significant enough is close enough to name. A stored
		// place name is the user's own answer, so an item that carries one is never remote.
		const bool is_remote = _locations && md && md->coordinate.is_valid() && core::is_empty(md->location_place) &&
		                       core::is_empty(md->location_state) &&
		                       attributed(md->coordinate).attribution == location_attribution::remote;

		if (is_remote == term.modifiers.positive)
		{
			result.type = search_result_type::match_location;
		}
	}
	else if (term.type == search_term_type::panorama)
	{
		// The file's own declaration. An image merely shaped like a panorama does not match, so a
		// wide crop of a landscape is not swept in with the photo spheres.
		const bool is_panorama = md && md->is_panorama();

		if (is_panorama == term.modifiers.positive)
		{
			result.type = search_result_type::match_flag;
		}
	}
	else if (term.type == search_term_type::film || term.type == search_term_type::episode)
	{
		// What the item's name, tags and folder's library kind make it; never a guess from its length.
		const auto wanted = term.type == search_term_type::film ? prop::media_kind::film : prop::media_kind::episode;
		const bool is_kind = md && md->kind == wanted;

		if (is_kind == term.modifiers.positive)
		{
			result.type = search_result_type::match_flag;
		}
	}
	else if (term.type == search_term_type::in_progress)
	{
		const bool started = md && md->is_in_progress();

		if (started == term.modifiers.positive)
		{
			result.type = search_result_type::match_flag;
		}
	}
	else if (term.type == search_term_type::feature)
	{
		const bool is_feature = has_feature(term.feature(), file.ft, md);

		if (is_feature == term.modifiers.positive)
		{
			result.type = search_result_type::match_flag;
		}
	}
	else if (term.type == search_term_type::face_found || term.type == search_term_type::face)
	{
		// docs/faces.md#8-searching: answered from face search's store, which holds the indexed collection's
		// pictures alone, so anything else finds nothing.
		const auto path = core::file_path(core::folder_path(folder_name), file.name);
		auto found = false;

		if (term.type == search_term_type::face_found)
		{
			found = faces::has_found_faces(path);
		}
		else if (const auto pictures = faces::pictures_like(term.text))
		{
			found = pictures->contains(path);
		}

		if (found == term.modifiers.positive)
		{
			result.type = search_result_type::match_flag;
		}
	}
	else if (term.type == search_term_type::text)
	{
		const auto match_folder = text_term_matches_folder(term, folder_name);

		// special case - exclusions can match folder name
		if (!term.modifiers.positive)
		{
			if (match_folder || contains_term(folder_name, term)) return result;
		}

		if (term.modifiers.positive && match_folder)
		{
			result.type = search_result_type::match_folder;
			result.text = folder_name;
		}
		else
		{
			auto match_text = compare_text(term, file, md);

			// docs/faces.md#8-searching: free text finds a person the face book names in the picture as it finds one
			// its metadata names.
			if (!match_text.is_match())
			{
				const auto name = matching_person(folder_name, file.name, md, term);
				if (!name.is_empty()) match_text = {search_result_type::match_prop, prop::person, name};
			}

			if (!match_text.is_match() && _locations && md && md->has_gps())
			{
				for (const auto name : _gps_names.at(*_locations, md->coordinate))
				{
					if (!name.is_empty() && contains_term(name, term))
					{
						match_text = {search_result_type::match_location, prop::null, name};
						break;
					}
				}
			}

			if (!match_text.is_match() && _locations && md)
			{
				if (const auto id = _gps_names.parent_of(*_locations, md->location_place, md->location_state,
				                                         md->location_country))
				{
					const auto city = _locations->find_by_id(id).place;
					if (contains_term(city, term)) match_text = {search_result_type::match_location, prop::null, city};
				}
			}

			if (match_text.is_match() && term.modifiers.positive)
			{
				// positive match
				result = match_text;
			}
			else if (!match_text.is_match() && !term.modifiers.positive)
			{
				// negative match
				result.type = search_result_type::match_text;
			}
		}
	}
	else if (term.is_date())
	{
		const bool match_date = is_date_match(term, file, md, _now_days);

		if (match_date == term.modifiers.positive)
		{
			result.type = search_result_type::match_date;
		}
	}
	else if (term.type == search_term_type::has_type)
	{
		if (file.ft != file_type::folder)
		{
			// docs/faces.md#8-searching: a name the face book gives a picture's faces is a name it holds.
			const bool match_has_type = term.key == prop::person
			                                ? !matching_person(folder_name, file.name, md, term).is_empty()
			                                : has_type(term.key, file, md);

			if (match_has_type == term.modifiers.positive)
			{
				result.type = search_result_type::has_type;
			}
		}
	}
	else if (term.type == search_term_type::value)
	{
		compare_result cmp;
		if (term.key == prop::person)
		{
			const auto name = matching_person(folder_name, file.name, md, term);
			if (!name.is_empty()) cmp = {true, 0, name};
		}
		else cmp = compare_val(term, file, md);

		const bool match_value = modifier_match(cmp, term.modifiers);

		if (match_value == term.modifiers.positive)
		{
			result.type = search_result_type::match_prop;
			result.key = term.key;
			result.text = cmp.val_matched;
		}
	}

	return result;
}

// Two titles that differ only in case, punctuation and spacing are one: "Dont Look Up" and "Don't Look Up".
static bool same_title(const std::string_view a, const std::string_view b)
{
	const auto next = [](const std::string_view s, size_t& i)
	{
		while (i < s.size() && !std::isalnum(static_cast<unsigned char>(s[i])) &&
		       static_cast<unsigned char>(s[i]) < 0x80)
			++i;
		return i < s.size() ? static_cast<char>(std::tolower(static_cast<unsigned char>(s[i]))) : '\0';
	};

	size_t i = 0;
	size_t j = 0;

	for (;;)
	{
		const auto ca = next(a, i);
		const auto cb = next(b, j);
		if (ca != cb) return false;
		if (ca == '\0') return true;
		++i;
		++j;
	}
}

struct df::search_matcher::on_this_day_relation
{
	search_t search;
	std::unique_ptr<search_matcher> matcher;
	int month = 0;
	int day = 0;
	int year = 0;
	int64_t seconds_into_day = 0;
};

static int64_t seconds_into_day(const core::date_t d)
{
	return static_cast<int64_t>(d.to_int64() % core::date_t::intervals_per_day / core::date_t::intervals_per_second);
}

// Capture time, as the time axis compares, and never a file's own stamp: a collection copied in one pass would
// otherwise share its day with every year it was copied in.
void df::search_matcher::relate_on_this_day()
{
	const auto taken = _search.related().metadata_created;
	if (!taken.is_valid()) return;

	const auto day = taken.date();
	auto relation = std::make_shared<on_this_day_relation>();
	relation->search = on_this_day_search(day.month, day.day, *current_on_this_day_exclusions());
	relation->matcher = std::make_unique<search_matcher>(relation->search, _now_days, _locations, _face_roster);
	relation->month = day.month;
	relation->day = day.day;
	relation->year = day.year;
	relation->seconds_into_day = seconds_into_day(taken);
	_on_this_day = std::move(relation);
}

std::optional<df::related_match> df::search_matcher::on_this_day_match(const file_path path,
                                                                       const index_file_item& file,
                                                                       const prop::item_metadata* const md) const
{
	if (!_on_this_day || !md) return {};

	const auto taken = md->created();
	if (!taken.is_valid()) return {};

	// Another year's day: the item's own day is the same time's. The day itself, and what Options leaves out, are
	// the search's to say, as they are when the panel's link opens it.
	const auto& relation = *_on_this_day;
	const auto day = taken.date();
	if (day.month != relation.month || day.day != relation.day || day.year == relation.year) return {};
	if (!relation.matcher->match_item(path, file).is_match()) return {};

	// The nearer years first, and in a year the nearer time of day, so a full group keeps the years closest to it.
	const auto years_apart = int64_t{std::abs(day.year - relation.year)};
	const auto time_apart = std::abs(seconds_into_day(taken) - relation.seconds_into_day);
	return related_match{related_axis::on_this_day, years_apart * 24 * 60 * 60 + time_apart};
}

// The axes are tried in priority order, so an item that qualifies several ways is reported once
// under its strongest relation and appears in exactly one group.
std::optional<df::related_match> df::search_matcher::evaluate_related(const file_path path,
                                                                      const index_file_item& file) const
{
	const auto& related = _search.related();

	// The item the search started at is part of its own answer, and must never displace a relation:
	// it sorts ahead of every match, so a full axis can never be the reason it disappears.
	if (path == related.path)
	{
		return related_match{related_axis::duplicate, -1};
	}

	const auto dup_rank = dup_match_rank(related, file);

	if (dup_rank >= 0)
	{
		return related_match{related_axis::duplicate, dup_rank};
	}

	const auto md = file.metadata.load();

	if (!md)
	{
		return {};
	}

	// The same film in another file: graded by whether its year agrees, or only one side gives a year. Films of
	// one title and different years - a remake - are different films.
	if (related.kind == prop::media_kind::film && md->kind == prop::media_kind::film &&
	    !core::is_empty(related.title) && same_title(md->title.sv(), related.title.sv()) &&
	    (related.year == 0 || md->year == 0 || related.year == md->year))
	{
		const auto year_agrees = related.year != 0 && related.year == md->year;
		return related_match{related_axis::film, year_agrees ? 0 : 1};
	}

	if (!core::is_empty(related.album) && icmp(md->album, related.album) == 0)
	{
		// Two artists can both have a "Greatest Hits", so a named artist on both sides has to agree.
		const auto artist_agrees = core::is_empty(related.album_artist) || core::is_empty(md->album_artist) ||
		                           icmp(md->album_artist, related.album_artist) == 0;

		if (artist_agrees)
		{
			const auto ordinal = static_cast<int64_t>(md->disk.x) * 1000 + md->track.x;
			return related_match{related_axis::album, std::abs(ordinal - related.track_ordinal())};
		}
	}

	if (!core::is_empty(related.show) && icmp(md->show, related.show) == 0)
	{
		const auto ordinal = static_cast<int64_t>(md->season) * 100000 + md->episode.x;
		return related_match{related_axis::series, std::abs(ordinal - related.episode_ordinal())};
	}

	// Capture time, not file time: a collection copied in one pass shares a file time, which would
	// make every item in it equally and meaninglessly close.
	const auto created = md->created();

	if (related.metadata_created.is_valid() && created.is_valid())
	{
		const auto delta = std::abs(created - related.metadata_created) /
		                   static_cast<int64_t>(date_t::intervals_per_second);

		if (delta <= related_time_window_seconds)
		{
			return related_match{related_axis::time, delta};
		}
	}

	if (const auto on_this_day = on_this_day_match(path, file, md.get()))
	{
		return on_this_day;
	}

	if (related.gps.is_valid() && md->coordinate.is_valid())
	{
		const auto km = related.gps.distance_in_kilometers(md->coordinate);

		if (km <= related_location_window_km)
		{
			return related_match{related_axis::location, static_cast<int64_t>(km * 1000.0)};
		}
	}

	return {};
}

df::search_result df::search_matcher::match_item(const file_path path, const index_file_item& file) const
{
	if (has_related)
	{
		const auto related = evaluate_related(path, file);

		if (!related)
		{
			return {};
		}

		// Any other terms still narrow a related search, and the relation has to survive them:
		// match_all_terms answers with its own result type and would otherwise lose the axis.
		if (!_search._terms.empty() &&
		    (!can_contain(file.search_presence) || !match_all_terms(path.folder().text(), file).is_match()))
		{
			return {};
		}

		search_result result;
		result.type = related_result_type(related->axis);
		result.distance = static_cast<int32_t>(related->distance);
		return result;
	}

	search_result result;

	if (_search.has_selector() && _search._terms.empty())
	{
		result.type = search_result_type::match_folder;
	}

	if (_search._terms.empty())
	{
		return result;
	}

	if (!can_contain(file.search_presence))
	{
		return {search_result_type::no_match};
	}

	return match_all_terms(path.folder().text(), file);
}

df::search_result df::search_matcher::match_all_terms(const core::cached folder_name, const index_file_item& file) const
{
	const auto md = file.metadata.load();
	return match_all_terms(folder_name, file, md.get());
}

df::search_result df::search_matcher::match_all_terms(const core::cached folder_name, const index_file_item& file,
                                                      const prop::item_metadata* const md) const
{
	if (_search._terms.size() == 1)
	{
		// optimisation for single term
		return match_term(folder_name, file, md, _search._terms[0]);
	}

	const auto matched = combine_search_terms<bool>(_search._terms, [&](const search_term& term)
	{ return match_term(folder_name, file, md, term).is_match(); }, [](bool& state, const bool value)
	{ state = state && value; }, [](bool& state, const bool value) { state = state || value; }, [] { return true; });

	return {matched ? search_result_type::match_multiple : search_result_type::no_match};
}

df::search_result df::search_matcher::match_folder(const core::cached folder_name, const core::cached name) const
{
	if (has_related)
	{
		return {};
	}

	index_file_item file;
	file.name = name;
	file.ft = file_type::folder;

	return match_all_terms(folder_name, file);
}
