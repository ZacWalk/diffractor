// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Tutorial scripts (app_tutorial.h has their grammar): the reader of a .dft, how long a beat's narration
// lasts - measured by tutorial.py, or guessed - and the player that acts a script out in the window, its pointer and
// keys given to the window as its own input and its pointer drawn by the recorder, while the window is filmed.

#include "app_tutorial.h"

#include "app.h"
#include "app_command_line.h"
#include "app_record.h"
#include "app_sidebar.h"
#include "app_toolbar.h"
#include "df_async.h"
#include "libdesktop/platform/input.h"
#include "libdesktop/platform/window.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/number.h"
#include "libdesktop/text/utf.h"
#include "libdesktop/ui/agent.h"
#include "libdesktop/ui/snapshot.h"
#include "model.h"
#include "model_index.h"
#include "model_items.h"
#include "ui_dialog.h"
#include "view_items.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static const double guessed_characters_per_second = 15.0;
static const double guessed_breath_seconds = 0.4;
static const double beat_gap_seconds = 0.6;
static const double lead_in_seconds = 1.5;
static const double lead_out_seconds = 2.0;
static const double glide_seconds = 0.8;
static const double click_seconds = 0.5;
static const double double_click_seconds = 0.7;
static const double key_seconds = 0.4;
static const double typing_characters_per_second = 11.0;
static const double typed_seconds = 0.3;
static const double open_seconds = 0.3;
static const int32_t wheel_detent = 120;
static const double settle_quiet_seconds = 0.5;
static const double settle_limit_seconds = 30.0;
static const double scene_settle_limit_seconds = 600.0;

static uint32_t g_active_tutorial_players = 0;

bool df_tutorial_is_running(void)
{
	return sys_atomic_load_u32(&g_active_tutorial_players) > 0;
}

static bool is_space_byte(uint8_t c)
{
	return c == ' ' || c == '\t';
}

static bool is_name_str(dd_string text)
{
	if (text.len == 0)
	{
		return false;
	}
	for (size_t i = 0; i < text.len; ++i)
	{
		const uint8_t c = text.p[i];
		const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' ||
		                c == '_';
		if (!ok)
		{
			return false;
		}
	}
	return true;
}

typedef struct script_field
{
	char text[DF_MESSAGE_CAP];
	size_t len;
	bool quoted;
} script_field;

enum
{
	DF_TUTORIAL_MAX_FIELDS = 16,
	DF_TUTORIAL_MAX_CUES = 32
};

static bool split_line(dd_string line, script_field* fields, size_t* out_count)
{
	*out_count = 0;
	size_t i = 0;

	while (true)
	{
		while (i < line.len && is_space_byte(line.p[i]))
		{
			++i;
		}
		if (i >= line.len)
		{
			break;
		}
		if (*out_count >= DF_TUTORIAL_MAX_FIELDS)
		{
			return false;
		}

		script_field* f = &fields[*out_count];
		memset(f, 0, sizeof *f);

		if (line.p[i] == '"')
		{
			const size_t start = i + 1;
			size_t close = start;
			while (close < line.len && line.p[close] != '"')
			{
				++close;
			}
			if (close >= line.len)
			{
				return false;
			}
			const dd_string sub = {line.p + start, close - start};
			const dd_string copied = df_text_copy(dd_slice_of((uint8_t*)f->text, sizeof f->text), sub);
			f->len = copied.len;
			f->quoted = true;
			i = close + 1;
		}
		else if (line.p[i] == '\'')
		{
			f->quoted = true;
			bool closed = false;
			++i;

			while (i < line.len)
			{
				const uint8_t c = line.p[i++];
				if (c == '\'')
				{
					closed = true;
					break;
				}
				uint8_t out_c = c;
				if (c == '\\' && i < line.len &&
				    (line.p[i] == 'n' || line.p[i] == '\'' || line.p[i] == '\\' || line.p[i] == '"'))
				{
					out_c = line.p[i] == 'n' ? (uint8_t)'\n' : line.p[i];
					++i;
				}
				if (f->len + 1 < sizeof f->text)
				{
					f->text[f->len++] = (char)out_c;
				}
			}
			f->text[f->len] = '\0';
			if (!closed)
			{
				return false;
			}
		}
		else
		{
			const size_t begin = i;
			while (i < line.len && !is_space_byte(line.p[i]))
			{
				++i;
			}
			const dd_string sub = {line.p + begin, i - begin};
			const dd_string copied = df_text_copy(dd_slice_of((uint8_t*)f->text, sizeof f->text), sub);
			f->len = copied.len;
		}

		if (f->quoted && i < line.len && !is_space_byte(line.p[i]))
		{
			return false;
		}
		++(*out_count);
	}

	return true;
}

static bool parse_number(dd_string text, double* out)
{
	if (text.len == 0 || text.len >= 64)
	{
		return false;
	}
	size_t dots = 0;
	size_t digits = 0;
	char buf[64];
	for (size_t i = 0; i < text.len; ++i)
	{
		const uint8_t c = text.p[i];
		if (c == '.')
		{
			++dots;
		}
		else if (c >= '0' && c <= '9')
		{
			++digits;
		}
		else
		{
			return false;
		}
		buf[i] = (char)c;
	}
	buf[text.len] = '\0';
	if (digits == 0 || dots > 1)
	{
		return false;
	}

	double val = 0.0;
	if (!txt_number_parse_double(dd_string_make((const uint8_t*)buf, text.len), &val) || !isfinite(val))
	{
		return false;
	}
	*out = val;
	return true;
}

typedef struct cue_span
{
	size_t begin;
	size_t end;
	char name[128];
} cue_span;

static size_t find_cues(dd_string narration, cue_span* out, size_t max_cues)
{
	size_t count = 0;
	size_t i = 0;
	while (i < narration.len && count < max_cues)
	{
		if (narration.p[i] != '{')
		{
			++i;
			continue;
		}
		size_t close = i + 1;
		while (close < narration.len && narration.p[close] != '}')
		{
			++close;
		}
		if (close >= narration.len)
		{
			break;
		}
		const dd_string name = {narration.p + i + 1, close - (i + 1)};
		if (is_name_str(name) && name.len < sizeof out[count].name)
		{
			out[count].begin = i;
			out[count].end = close + 1;
			df_text_copy(dd_slice_of((uint8_t*)out[count].name, sizeof out[count].name), name);
			++count;
			i = close + 1;
		}
		else
		{
			++i;
		}
	}
	return count;
}

typedef struct named_command
{
	dd_string name;
	df_command command;
} named_command;

static const named_command named_commands[] = {
	{DD_STR("back"), DF_CMD_BROWSE_BACK},
	{DD_STR("forward"), DF_CMD_BROWSE_FORWARD},
	{DD_STR("next"), DF_CMD_BROWSE_NEXT_ITEM},
	{DD_STR("previous"), DF_CMD_BROWSE_PREVIOUS_ITEM},
	{DD_STR("next-group"), DF_CMD_BROWSE_NEXT_GROUP},
	{DD_STR("previous-group"), DF_CMD_BROWSE_PREVIOUS_GROUP},
	{DD_STR("parent"), DF_CMD_BROWSE_PARENT},
	{DD_STR("search"), DF_CMD_BROWSE_SEARCH},
	{DD_STR("items"), DF_CMD_VIEW_ITEMS},
	{DD_STR("fullscreen"), DF_CMD_VIEW_FULLSCREEN},
	{DD_STR("sidebar"), DF_CMD_VIEW_SHOW_SIDEBAR},
	{DD_STR("details"), DF_CMD_OPTION_TOGGLE_DETAILS},
	{DD_STR("zoom"), DF_CMD_VIEW_ZOOM},
	{DD_STR("zoom-in"), DF_CMD_VIEW_ZOOM_IN},
	{DD_STR("zoom-out"), DF_CMD_VIEW_ZOOM_OUT},
	{DD_STR("play"), DF_CMD_PLAY},
	{DD_STR("slideshow"), DF_CMD_SLIDESHOW},
	{DD_STR("rate-0"), DF_CMD_RATE_NONE},
	{DD_STR("rate-1"), DF_CMD_RATE_1},
	{DD_STR("rate-2"), DF_CMD_RATE_2},
	{DD_STR("rate-3"), DF_CMD_RATE_3},
	{DD_STR("rate-4"), DF_CMD_RATE_4},
	{DD_STR("rate-5"), DF_CMD_RATE_5},
	{DD_STR("reject"), DF_CMD_RATE_REJECTED},
	{DD_STR("label-select"), DF_CMD_LABEL_SELECT},
	{DD_STR("label-second"), DF_CMD_LABEL_SECOND},
	{DD_STR("label-approved"), DF_CMD_LABEL_APPROVED},
	{DD_STR("label-review"), DF_CMD_LABEL_REVIEW},
	{DD_STR("label-to-do"), DF_CMD_LABEL_TO_DO},
	{DD_STR("label-none"), DF_CMD_LABEL_NONE},
	{DD_STR("pin"), DF_CMD_PIN_ITEM},
	{DD_STR("related"), DF_CMD_SEARCH_RELATED},
	{DD_STR("select-all"), DF_CMD_SELECT_ALL},
	{DD_STR("select-none"), DF_CMD_SELECT_NOTHING},
	{DD_STR("group-taken"), DF_CMD_GROUP_ORIGINAL},
	{DD_STR("group-type"), DF_CMD_GROUP_FILE_TYPE},
	{DD_STR("group-folder"), DF_CMD_GROUP_FOLDER},
	{DD_STR("group-location"), DF_CMD_GROUP_LOCATION},
	{DD_STR("group-rating"), DF_CMD_GROUP_RATING},
	{DD_STR("group-camera"), DF_CMD_GROUP_CAMERA},
	{DD_STR("sort-name"), DF_CMD_SORT_NAME},
	{DD_STR("sort-taken"), DF_CMD_SORT_DATE_ORIGINAL},
	{DD_STR("sort-size"), DF_CMD_SORT_SIZE},
	{DD_STR("filter-photos"), DF_CMD_FILTER_PHOTOS},
	{DD_STR("filter-videos"), DF_CMD_FILTER_VIDEOS},
	{DD_STR("filter-audio"), DF_CMD_FILTER_AUDIO},
	{DD_STR("tag"), DF_CMD_TOOL_TAG},
	{DD_STR("edit"), DF_CMD_TOOL_EDIT},
	{DD_STR("metadata"), DF_CMD_TOOL_EDIT_METADATA},
	{DD_STR("description"), DF_CMD_TOOL_EDIT_DESCRIPTION},
	{DD_STR("adjust-date"), DF_CMD_TOOL_ADJUST_DATE},
	{DD_STR("rename"), DF_CMD_TOOL_RENAME},
	{DD_STR("convert"), DF_CMD_TOOL_CONVERT},
	{DD_STR("locate"), DF_CMD_TOOL_LOCATE},
	{DD_STR("explore"), DF_CMD_EXPLORE},
	{DD_STR("rotate-clockwise"), DF_CMD_TOOL_ROTATE_CLOCKWISE},
	{DD_STR("rotate-anticlockwise"), DF_CMD_TOOL_ROTATE_ANTICLOCKWISE},
	{DD_STR("auto-color"), DF_CMD_EDIT_ITEM_AUTO_COLOR},
	{DD_STR("auto-straighten"), DF_CMD_EDIT_ITEM_AUTO_STRAIGHTEN},
	{DD_STR("auto-document"), DF_CMD_EDIT_ITEM_AUTO_DOCUMENT},
	{DD_STR("save"), DF_CMD_EDIT_ITEM_SAVE},
	{DD_STR("movie"), DF_CMD_TOOL_MOVIE},
	{DD_STR("movie-add-text"), DF_CMD_TOOL_MOVIE_ADD_TEXT},
	{DD_STR("import"), DF_CMD_TOOL_IMPORT},
	{DD_STR("sync"), DF_CMD_TOOL_SYNC},
	{DD_STR("share"), DF_CMD_TOOL_SHARE},
	{DD_STR("run"), DF_CMD_TOOL_RUN},
	{DD_STR("close"), DF_CMD_VIEW_CLOSE},
	{DD_STR("cancel"), DF_CMD_VIEW_CANCEL},
	{DD_STR("options"), DF_CMD_OPTIONS},
};

df_command df_tutorial_command(dd_string name)
{
	for (size_t i = 0; i < sizeof named_commands / sizeof named_commands[0]; ++i)
	{
		if (df_text_ieq(named_commands[i].name, name))
		{
			return named_commands[i].command;
		}
	}
	return df_command_from_name(name);
}

/* ---- Script & narration structs ------------------------------------------------------------------------------ */

void df_tutorial_script_init(df_tutorial_script* s)
{
	memset(s, 0, sizeof *s);
	df_array_init(&s->scene, sizeof(df_tutorial_step));
	df_array_init(&s->beats, sizeof(df_tutorial_beat));
	df_array_init(&s->problems, sizeof(df_tutorial_line_msg));
}

void df_tutorial_script_free(df_tutorial_script* s)
{
	df_array_free(&s->scene);
	for (size_t i = 0; i < s->beats.count; ++i)
	{
		df_tutorial_beat* b = (df_tutorial_beat*)df_array_at(&s->beats, i);
		df_array_free(&b->steps);
	}
	df_array_free(&s->beats);
	df_array_free(&s->problems);
}

void df_tutorial_narration_init(df_tutorial_narration* n)
{
	memset(n, 0, sizeof *n);
	df_array_init(&n->cues, sizeof(df_tutorial_cue));
}

void df_tutorial_narration_free(df_tutorial_narration* n)
{
	df_array_free(&n->cues);
}

bool df_tutorial_narration_cue(const df_tutorial_narration* n, dd_string name, double* out_seconds)
{
	for (size_t i = 0; i < n->cues.count; ++i)
	{
		const df_tutorial_cue* c = (const df_tutorial_cue*)df_array_at(&n->cues, i);
		if (dd_string_eq(df_cs(c->name), name))
		{
			if (out_seconds != NULL)
			{
				*out_seconds = c->seconds;
			}
			return true;
		}
	}
	return false;
}

void df_tutorial_outcome_init(df_tutorial_outcome* o)
{
	memset(o, 0, sizeof *o);
	df_array_init(&o->beats, sizeof(df_tutorial_beat_time));
}

void df_tutorial_outcome_free(df_tutorial_outcome* o)
{
	df_array_free(&o->beats);
}

dd_string df_tutorial_spoken_text(dd_string narration, dd_slice_u8 out)
{
	if (out.len == 0)
	{
		return df_string_empty();
	}

	char raw[DF_MESSAGE_CAP];
	size_t raw_len = 0;

	cue_span cues[DF_TUTORIAL_MAX_CUES];
	const size_t cue_count = find_cues(narration, cues, DF_TUTORIAL_MAX_CUES);
	size_t at = 0;

	for (size_t i = 0; i < cue_count; ++i)
	{
		const size_t seg = cues[i].begin - at;
		const size_t copy_len = df_min_size(seg, sizeof raw - 1 - raw_len);
		if (copy_len > 0)
		{
			memcpy(raw + raw_len, narration.p + at, copy_len);
			raw_len += copy_len;
		}
		at = cues[i].end;
	}
	if (at < narration.len)
	{
		const size_t seg = narration.len - at;
		const size_t copy_len = df_min_size(seg, sizeof raw - 1 - raw_len);
		if (copy_len > 0)
		{
			memcpy(raw + raw_len, narration.p + at, copy_len);
			raw_len += copy_len;
		}
	}

	size_t dst_len = 0;
	for (size_t i = 0; i < raw_len; ++i)
	{
		const uint8_t c = (uint8_t)raw[i];
		if (is_space_byte(c) && (dst_len == 0 || is_space_byte(out.p[dst_len - 1])))
		{
			continue;
		}
		if ((c == '.' || c == ',' || c == ';' || c == ':' || c == '!' || c == '?') && dst_len > 0 &&
		    is_space_byte(out.p[dst_len - 1]))
		{
			--dst_len;
		}
		if (dst_len + 1 < out.len)
		{
			out.p[dst_len++] = is_space_byte(c) ? (uint8_t)' ' : c;
		}
	}

	while (dst_len > 0 && is_space_byte(out.p[dst_len - 1]))
	{
		--dst_len;
	}
	out.p[dst_len] = '\0';
	return (dd_string){out.p, dst_len};
}

df_tutorial_narration df_estimate_tutorial_narration(dd_string narration)
{
	df_tutorial_narration result;
	df_tutorial_narration_init(&result);

	uint8_t buf[DF_MESSAGE_CAP];
	const dd_string spoken_str = df_tutorial_spoken_text(narration, dd_slice_of(buf, sizeof buf));
	const double spoken = (double)txt_utf8_count(spoken_str);
	const double speaking = spoken / guessed_characters_per_second;
	result.seconds = speaking + guessed_breath_seconds;

	cue_span cues[DF_TUTORIAL_MAX_CUES];
	const size_t cue_count = find_cues(narration, cues, DF_TUTORIAL_MAX_CUES);
	for (size_t i = 0; i < cue_count; ++i)
	{
		const dd_string prefix = {narration.p, cues[i].begin};
		const dd_string before_str = df_tutorial_spoken_text(prefix, dd_slice_of(buf, sizeof buf));
		const double before = (double)txt_utf8_count(before_str);
		df_tutorial_cue* c = (df_tutorial_cue*)df_array_push(&result.cues);
		if (c != NULL)
		{
			df_text_copy(dd_slice_of((uint8_t*)c->name, sizeof c->name), df_cs(cues[i].name));
			c->seconds = spoken > 0.0 ? speaking * before / spoken : 0.0;
		}
	}

	return result;
}

static dd_string strip_bom(dd_string text)
{
	if (text.len >= 3 && text.p[0] == 0xEF && text.p[1] == 0xBB && text.p[2] == 0xBF)
	{
		return (dd_string){text.p + 3, text.len - 3};
	}
	return text;
}

static dd_string next_line(dd_string* cursor)
{
	size_t end = 0;
	while (end < cursor->len && cursor->p[end] != '\n')
	{
		++end;
	}
	dd_string line = {cursor->p, end};
	if (end < cursor->len)
	{
		cursor->p += end + 1;
		cursor->len -= end + 1;
	}
	else
	{
		cursor->p += cursor->len;
		cursor->len = 0;
	}
	if (line.len > 0 && line.p[line.len - 1] == '\r')
	{
		--line.len;
	}
	return line;
}

bool df_parse_tutorial_timing(dd_string text, df_tutorial_narration* out)
{
	df_tutorial_narration_init(out);
	out->measured = true;
	bool has_length = false;

	dd_string cur = strip_bom(text);
	while (cur.len > 0)
	{
		const dd_string line = next_line(&cur);
		dd_string parts[4];
		size_t pcount = 0;
		size_t at = 0;
		while (at <= line.len && pcount < 4)
		{
			size_t tab = at;
			while (tab < line.len && line.p[tab] != '\t')
			{
				++tab;
			}
			parts[pcount++] = (dd_string){line.p + at, tab - at};
			if (tab >= line.len)
			{
				break;
			}
			at = tab + 1;
		}

		if (pcount >= 2 && dd_string_eq(parts[0], df_cs("length")))
		{
			double sec = 0.0;
			if (parse_number(parts[1], &sec))
			{
				out->seconds = sec;
				has_length = true;
			}
		}
		else if (pcount >= 3 && dd_string_eq(parts[0], df_cs("cue")) && is_name_str(parts[1]))
		{
			double sec = 0.0;
			if (parse_number(parts[2], &sec))
			{
				df_tutorial_cue* c = (df_tutorial_cue*)df_array_push(&out->cues);
				if (c != NULL)
				{
					df_text_copy(dd_slice_of((uint8_t*)c->name, sizeof c->name), parts[1]);
					c->seconds = sec;
				}
			}
		}
	}

	if (!has_length)
	{
		df_tutorial_narration_free(out);
		return false;
	}
	return true;
}

static void add_problem(df_tutorial_script* script, int32_t line_no, const char* msg)
{
	df_tutorial_line_msg* p = (df_tutorial_line_msg*)df_array_push(&script->problems);
	if (p != NULL)
	{
		snprintf(p->text, sizeof p->text, "line %d: %s", line_no, msg);
	}
}

static void add_problem_about(df_tutorial_script* script, int32_t line_no, const char* before, dd_string subject,
                              const char* after)
{
	char msg[256];
	const dd_slice_u8 out = dd_slice_of(msg, sizeof msg);
	(void)df_text_copy(out, df_cs(before));
	(void)df_text_append(out, subject);
	(void)df_text_append(out, df_cs(after));
	add_problem(script, line_no, msg);
}

static df_tutorial_script parse_tutorial_script(dd_string text, bool* refused)
{
	df_tutorial_script script;
	df_tutorial_script_init(&script);
	const size_t fields_size = sizeof(script_field) * DF_TUTORIAL_MAX_FIELDS;
	script_field* fields = NULL;

	dd_string cur = strip_bom(text);
	int32_t number = 0;

	while (cur.len > 0)
	{
		dd_string line = next_line(&cur);
		++number;

		while (line.len > 0 && is_space_byte(line.p[0]))
		{
			++line.p;
			--line.len;
		}
		if (line.len == 0 || line.p[0] == '#')
		{
			continue;
		}

		if (fields == NULL)
		{
			fields = dd_alloc(df_alloc(), fields_size);
			if (fields == NULL)
			{
				if (refused != NULL)
				{
					*refused = true;
				}
				add_problem(&script, number, "no memory to read the script");
				break;
			}
		}
		size_t field_count = 0;
		if (!split_line(line, fields, &field_count) || field_count == 0 || fields[0].quoted)
		{
			add_problem(&script, number, "a quote is left open, or runs into what follows it");
			continue;
		}

		const dd_string verb = {(const uint8_t*)fields[0].text, fields[0].len};

		if (dd_string_eq(verb, df_cs("say")))
		{
			if (field_count != 3 || fields[1].quoted || !fields[2].quoted)
			{
				add_problem(&script, number,
				            "say takes an id - letters, digits, - and _ - and its narration in quotes");
				continue;
			}
			const dd_string id = {(const uint8_t*)fields[1].text, fields[1].len};
			if (!is_name_str(id))
			{
				add_problem(&script, number,
				            "say takes an id - letters, digits, - and _ - and its narration in quotes");
				continue;
			}
			bool dup = false;
			for (size_t i = 0; i < script.beats.count; ++i)
			{
				const df_tutorial_beat* b = (const df_tutorial_beat*)df_array_at(&script.beats, i);
				if (dd_string_eq(df_cs(b->id), id))
				{
					char msg[256];
					snprintf(msg, sizeof msg, "another beat is already %s", b->id);
					add_problem(&script, number, msg);
					dup = true;
					break;
				}
			}
			if (dup)
			{
				continue;
			}
			df_tutorial_beat* beat = (df_tutorial_beat*)df_array_push(&script.beats);
			if (beat != NULL)
			{
				df_text_copy(dd_slice_of((uint8_t*)beat->id, sizeof beat->id), id);
				df_text_copy(dd_slice_of((uint8_t*)beat->narration, sizeof beat->narration),
				             (dd_string){(const uint8_t*)fields[2].text, fields[2].len});
				beat->line = number;
				df_array_init(&beat->steps, sizeof(df_tutorial_step));
			}
			continue;
		}

		df_tutorial_step step;
		memset(&step, 0, sizeof step);
		step.line = number;
		size_t used = 1;

		if (dd_string_eq(verb, df_cs("cue")))
		{
			step.kind = DF_TUTORIAL_STEP_CUE;
			if (script.beats.count == 0 || field_count < 2 || fields[1].quoted)
			{
				add_problem(&script, number, "cue names a {cue} in its beat's narration");
				continue;
			}
			const df_tutorial_beat* last_beat = (const df_tutorial_beat*)df_array_at(&script.beats,
			                                                                         script.beats.count - 1);
			cue_span cues[DF_TUTORIAL_MAX_CUES];
			const size_t cue_count = find_cues(df_cs(last_beat->narration), cues, DF_TUTORIAL_MAX_CUES);
			bool found_cue = false;
			for (size_t c = 0; c < cue_count; ++c)
			{
				if (strcmp(cues[c].name, fields[1].text) == 0)
				{
					found_cue = true;
					break;
				}
			}
			if (!found_cue)
			{
				add_problem_about(&script, number, "the narration has no {", df_cs(fields[1].text), "}");
				continue;
			}
			df_text_copy(dd_slice_of((uint8_t*)step.text, sizeof step.text), df_cs(fields[1].text));
			used = 2;
		}
		else if (dd_string_eq(verb, df_cs("wait")))
		{
			step.kind = DF_TUTORIAL_STEP_WAIT;
			double sec = 0.0;
			if (field_count < 2 || fields[1].quoted ||
			    !parse_number((dd_string){(const uint8_t*)fields[1].text, fields[1].len}, &sec))
			{
				add_problem(&script, number, "wait takes a number of seconds");
				continue;
			}
			step.seconds = sec;
			used = 2;
		}
		else if (dd_string_eq(verb, df_cs("settle")))
		{
			step.kind = DF_TUTORIAL_STEP_SETTLE;
		}
		else if (dd_string_eq(verb, df_cs("point")) || dd_string_eq(verb, df_cs("drag")))
		{
			step.kind = dd_string_eq(verb, df_cs("point")) ? DF_TUTORIAL_STEP_POINT : DF_TUTORIAL_STEP_DRAG;
			const bool has_name = field_count >= 2 && !fields[1].quoted;
			const dd_string name = has_name ? (dd_string){(const uint8_t*)fields[1].text, fields[1].len}
			                                : df_string_empty();
			used = 2;

			static const struct
			{
				dd_string name;
				df_tutorial_anchor_kind kind;
			} places[] = {
				{DD_STR("address"), DF_TUTORIAL_ANCHOR_ADDRESS},   {DD_STR("sidebar"), DF_TUTORIAL_ANCHOR_SIDEBAR},
				{DD_STR("types"), DF_TUTORIAL_ANCHOR_TYPES},       {DD_STR("map"), DF_TUTORIAL_ANCHOR_MAP},
				{DD_STR("calendar"), DF_TUTORIAL_ANCHOR_CALENDAR}, {DD_STR("items"), DF_TUTORIAL_ANCHOR_ITEMS},
				{DD_STR("preview"), DF_TUTORIAL_ANCHOR_PREVIEW},   {DD_STR("view"), DF_TUTORIAL_ANCHOR_VIEW},
			};

			bool matched_place = false;
			for (size_t p = 0; p < sizeof places / sizeof places[0]; ++p)
			{
				if (dd_string_eq(places[p].name, name))
				{
					step.anchor.kind = places[p].kind;
					matched_place = true;
					break;
				}
			}

			if (matched_place)
			{
			}
			else if (dd_string_eq(name, df_cs("month")))
			{
				step.anchor.kind = DF_TUTORIAL_ANCHOR_MONTH;
				const dd_string m = (field_count >= 3 && !fields[2].quoted)
				                        ? (dd_string){(const uint8_t*)fields[2].text, fields[2].len}
				                        : df_string_empty();
				double yr = 0.0;
				double mo = 0.0;
				if (m.len != 7 || m.p[4] != '-' || !parse_number((dd_string){m.p, 4}, &yr) ||
				    !parse_number((dd_string){m.p + 5, 2}, &mo) || mo < 1.0 || mo > 12.0)
				{
					char msg[128];
					snprintf(msg, sizeof msg, "%s month takes the month as yyyy-mm",
					         step.kind == DF_TUTORIAL_STEP_POINT ? "point" : "drag");
					add_problem(&script, number, msg);
					continue;
				}
				step.anchor.year = (int32_t)yr;
				step.anchor.month = (int32_t)mo;
				used = 3;
			}
			else if (dd_string_eq(name, df_cs("button")))
			{
				step.anchor.kind = DF_TUTORIAL_ANCHOR_BUTTON;
				const df_command cmd = (field_count >= 3 && !fields[2].quoted)
				                           ? df_tutorial_command(
												 (dd_string){(const uint8_t*)fields[2].text, fields[2].len})
				                           : DF_CMD_NONE;
				if (cmd == DF_CMD_NONE)
				{
					char msg[128];
					snprintf(msg, sizeof msg, "%s button takes the name of a command",
					         step.kind == DF_TUTORIAL_STEP_POINT ? "point" : "drag");
					add_problem(&script, number, msg);
					continue;
				}
				step.anchor.command = cmd;
				used = 3;
			}
			else if (dd_string_eq(name, df_cs("tile")))
			{
				step.anchor.kind = DF_TUTORIAL_ANCHOR_TILE;
				if (field_count < 3 || !fields[2].quoted || fields[2].len == 0)
				{
					char msg[128];
					snprintf(msg, sizeof msg, "%s tile takes a file name in quotes",
					         step.kind == DF_TUTORIAL_STEP_POINT ? "point" : "drag");
					add_problem(&script, number, msg);
					continue;
				}
				df_text_copy(dd_slice_of((uint8_t*)step.anchor.name, sizeof step.anchor.name),
				             (dd_string){(const uint8_t*)fields[2].text, fields[2].len});
				step.anchor.x = 0.5;
				step.anchor.y = 0.5;
				used = 3;

				double x = 0.0;
				double y = 0.0;
				if (field_count >= 5 && !fields[3].quoted && !fields[4].quoted &&
				    parse_number((dd_string){(const uint8_t*)fields[3].text, fields[3].len}, &x) &&
				    parse_number((dd_string){(const uint8_t*)fields[4].text, fields[4].len}, &y))
				{
					if (x > 1.0 || y > 1.0)
					{
						add_problem(&script, number, "a point in a tile is x and y, each from 0 to 1");
						continue;
					}
					step.anchor.x = x;
					step.anchor.y = y;
					used = 5;
				}
			}
			else if (dd_string_eq(name, df_cs("at")) || dd_string_eq(name, df_cs("presentation")))
			{
				step.anchor.kind = dd_string_eq(name, df_cs("at")) ? DF_TUTORIAL_ANCHOR_AT
				                                                   : DF_TUTORIAL_ANCHOR_PRESENTATION;
				double x = 0.0;
				double y = 0.0;
				if (field_count < 4 || fields[2].quoted || fields[3].quoted ||
				    !parse_number((dd_string){(const uint8_t*)fields[2].text, fields[2].len}, &x) ||
				    !parse_number((dd_string){(const uint8_t*)fields[3].text, fields[3].len}, &y) || x > 1.0 || y > 1.0)
				{
					char msg[128];
					snprintf(msg, sizeof msg, "%s %s takes x and y, each from 0 to 1",
					         step.kind == DF_TUTORIAL_STEP_POINT ? "point" : "drag",
					         step.anchor.kind == DF_TUTORIAL_ANCHOR_AT ? "at" : "presentation");
					add_problem(&script, number, msg);
					continue;
				}
				step.anchor.x = x;
				step.anchor.y = y;
				used = 4;
			}
			else
			{
				const char* prompt = step.kind == DF_TUTORIAL_STEP_POINT ? "point to what? " : "drag to what? ";
				add_problem_about(&script, number, prompt, has_name ? name : df_string_empty(), " is no anchor");
				continue;
			}

			if (used < field_count && !fields[used].quoted)
			{
				double glide = 0.0;
				if (!parse_number((dd_string){(const uint8_t*)fields[used].text, fields[used].len}, &glide))
				{
					add_problem(&script, number, "a pointer glides for a number of seconds");
					continue;
				}
				step.seconds = glide;
				++used;
			}
		}
		else if (dd_string_eq(verb, df_cs("hide")))
		{
			step.kind = DF_TUTORIAL_STEP_HIDE;
		}
		else if (dd_string_eq(verb, df_cs("click")) || dd_string_eq(verb, df_cs("double-click")) ||
		         dd_string_eq(verb, df_cs("right-click")))
		{
			step.kind = dd_string_eq(verb, df_cs("click"))          ? DF_TUTORIAL_STEP_CLICK
			            : dd_string_eq(verb, df_cs("double-click")) ? DF_TUTORIAL_STEP_DOUBLE_CLICK
			                                                        : DF_TUTORIAL_STEP_RIGHT_CLICK;
			for (; used < field_count && !fields[used].quoted; ++used)
			{
				if (strcmp(fields[used].text, "ctrl") == 0)
				{
					step.mods |= PF_MOD_CTRL;
				}
				else if (strcmp(fields[used].text, "shift") == 0)
				{
					step.mods |= PF_MOD_SHIFT;
				}
				else
				{
					break;
				}
			}
		}
		else if (dd_string_eq(verb, df_cs("wheel")))
		{
			step.kind = DF_TUTORIAL_STEP_WHEEL;
			const bool has_way = field_count >= 2 && !fields[1].quoted;
			const bool is_up = has_way && strcmp(fields[1].text, "up") == 0;
			const bool is_down = has_way && strcmp(fields[1].text, "down") == 0;
			double notches = 1.0;
			bool notches_ok = true;
			if (field_count >= 3)
			{
				notches_ok = !fields[2].quoted &&
				             parse_number((dd_string){(const uint8_t*)fields[2].text, fields[2].len}, &notches);
			}
			if ((!is_up && !is_down) || !notches_ok || notches < 1.0 || notches > 50.0)
			{
				add_problem(&script, number, "wheel turns up or down, by a number of notches from 1 to 50");
				continue;
			}
			step.notches = (int32_t)notches * (is_up ? 1 : -1);
			used = field_count >= 3 ? 3 : 2;
		}
		else if (dd_string_eq(verb, df_cs("type")) || dd_string_eq(verb, df_cs("text")))
		{
			step.kind = dd_string_eq(verb, df_cs("type")) ? DF_TUTORIAL_STEP_TYPE : DF_TUTORIAL_STEP_TEXT;
			if (field_count < 2 || !fields[1].quoted)
			{
				add_problem(&script, number,
				            step.kind == DF_TUTORIAL_STEP_TYPE ? "type takes its text in quotes"
				                                               : "text takes its text in quotes");
				continue;
			}
			df_text_copy(dd_slice_of((uint8_t*)step.text, sizeof step.text),
			             (dd_string){(const uint8_t*)fields[1].text, fields[1].len});
			used = 2;
		}
		else if (dd_string_eq(verb, df_cs("key")))
		{
			step.kind = DF_TUTORIAL_STEP_KEY;
			if (field_count < 2 || fields[1].quoted ||
			    !ui_agent_parse_key_chord((dd_string){(const uint8_t*)fields[1].text, fields[1].len}, &step.key,
			                              &step.mods))
			{
				add_problem_about(&script, number, "key ", field_count >= 2 ? df_cs(fields[1].text) : df_string_empty(),
				                  " is no key");
				continue;
			}
			used = 2;
		}
		else if (dd_string_eq(verb, df_cs("command")))
		{
			step.kind = DF_TUTORIAL_STEP_COMMAND;
			const df_command cmd = (field_count >= 2 && !fields[1].quoted)
			                           ? df_tutorial_command((dd_string){(const uint8_t*)fields[1].text, fields[1].len})
			                           : DF_CMD_NONE;
			if (cmd == DF_CMD_NONE)
			{
				add_problem_about(&script, number, "command ",
				                  field_count >= 2 ? df_cs(fields[1].text) : df_string_empty(),
				                  " is not one a script can run");
				continue;
			}
			step.command = cmd;
			used = 2;
		}
		else if (dd_string_eq(verb, df_cs("open")))
		{
			step.kind = DF_TUTORIAL_STEP_OPEN;
			if (field_count >= 2 && fields[1].quoted)
			{
				df_text_copy(dd_slice_of((uint8_t*)step.text, sizeof step.text),
				             (dd_string){(const uint8_t*)fields[1].text, fields[1].len});
				used = 2;
			}
		}
		else if (dd_string_eq(verb, df_cs("select")))
		{
			step.kind = DF_TUTORIAL_STEP_SELECT;
			if (field_count < 2 || !fields[1].quoted || fields[1].len == 0)
			{
				add_problem(&script, number, "select takes a file name in quotes");
				continue;
			}
			df_text_copy(dd_slice_of((uint8_t*)step.text, sizeof step.text),
			             (dd_string){(const uint8_t*)fields[1].text, fields[1].len});
			used = 2;
			if (field_count >= 3 && !fields[2].quoted && strcmp(fields[2].text, "ctrl") == 0)
			{
				step.mods |= PF_MOD_CTRL;
				used = 3;
			}
		}
		else if (dd_string_eq(verb, df_cs("tooltips")))
		{
			step.kind = DF_TUTORIAL_STEP_TOOLTIPS;
			if (field_count < 2 || fields[1].quoted ||
			    (strcmp(fields[1].text, "on") != 0 && strcmp(fields[1].text, "off") != 0))
			{
				add_problem(&script, number, "tooltips is on or off");
				continue;
			}
			step.on = strcmp(fields[1].text, "on") == 0;
			used = 2;
		}
		else if (dd_string_eq(verb, df_cs("list")))
		{
			step.kind = DF_TUTORIAL_STEP_LIST;
		}
		else
		{
			add_problem_about(&script, number, "", verb, " is not a step");
			continue;
		}

		if (used < field_count)
		{
			add_problem_about(&script, number, "", verb, " has more than it takes");
			continue;
		}

		df_array* target = script.beats.count == 0
		                       ? &script.scene
		                       : &((df_tutorial_beat*)df_array_at(&script.beats, script.beats.count - 1))->steps;
		df_tutorial_step* slot = (df_tutorial_step*)df_array_push(target);
		if (slot != NULL)
		{
			*slot = step;
		}
	}

	dd_free(df_alloc(), fields, fields_size);
	return script;
}

df_tutorial_script df_parse_tutorial_script(dd_string text)
{
	return parse_tutorial_script(text, NULL);
}

/* ---- Tutorial player ----------------------------------------------------------------------------------------- */

typedef enum df_tutorial_stage
{
	DF_TUTORIAL_STAGE_LOADING = 0,
	DF_TUTORIAL_STAGE_WAITING_FOR_WINDOW,
	DF_TUTORIAL_STAGE_SETTING_SCENE,
	DF_TUTORIAL_STAGE_STARTING_RECORDING,
	DF_TUTORIAL_STAGE_LEAD_IN,
	DF_TUTORIAL_STAGE_BEATS,
	DF_TUTORIAL_STAGE_LEAD_OUT,
	DF_TUTORIAL_STAGE_FINISHED
} df_tutorial_stage;

struct df_tutorial_player
{
	const dd_allocator* alloc;
	df_view_state* vs;
	df_tutorial_options options;
	char script_buf[DF_PATH_CAP];
	char text_buf[DF_MESSAGE_CAP];
	char record_buf[DF_PATH_CAP];
	df_tutorial_outcome outcome;

	df_tutorial_stage stage;
	double stage_started;
	df_tutorial_script script;
	df_array narration; /* df_tutorial_narration */

	size_t beat;
	double beat_started;
	size_t step;
	bool step_begun;
	double step_started;
	double step_seconds;
	double settled_since;
	size_t typed;

	bool pointer_shown;
	ld_point pointer_from;
	ld_point pointer_to;
	double pointer_moved;
	double pointer_seconds;
	bool has_pointed;
	df_tutorial_anchor pointed;
	bool has_hovered;
	ld_point hovered;
	bool has_hovered_elsewhere;
	ld_point hovered_elsewhere;
	bool dragging;
	bool drag_press_pending;
	uint64_t drag_window;
	ld_point dragged_to;

	bool tooltips;
	bool owns_recording;
	double started;
	double film_started;
	bool ticking;
	bool waiting;
	uint32_t alive; /* atomic, for async load */
	df_shared* load_guard;
};

typedef struct tutorial_load_guard
{
	df_shared shared;
	df_tutorial_player* player;
} tutorial_load_guard;

static double player_now(void)
{
	return (double)sys_monotonic_ns() / 1e9;
}

static void player_say(const df_tutorial_player* p, dd_string text)
{
	df_log(df_cs("tutorial_player"), text);
	if (p->options.said != NULL)
	{
		p->options.said(p->options.said_ctx, text);
	}
}

static dd_string player_shown(const df_tutorial_player* p, dd_slice_u8 out)
{
	const df_view_type vm = p->vs->view_mode;
	const char* view_str = vm == DF_VIEW_TYPE_ITEMS   ? "items"
	                       : vm == DF_VIEW_TYPE_MEDIA ? (p->vs->is_full_screen ? "full screen" : "media")
	                                                  : "a task";
	char search_buf[DF_PATH_CAP];
	const dd_string stext = df_search_text(&p->vs->search, dd_slice_of((uint8_t*)search_buf, sizeof search_buf));
	char msg[DF_LINE_CAP];
	snprintf(msg, sizeof msg, "%s, '%.*s', %zu selected", view_str, (int)stext.len,
	         stext.p != NULL ? (const char*)stext.p : "", p->vs->selected.items.count);
	return df_text_copy(out, df_cs(msg));
}

static void player_enter(df_tutorial_player* p, df_tutorial_stage s)
{
	p->stage = s;
	p->stage_started = player_now();
	p->step = 0;
	p->step_begun = false;
}

static uint64_t window_at_screen_point(ld_point at)
{
	if (pf_window_exists(DF_WINDOW_OTHER_SCREEN))
	{
		pf_window_info info;
		if (pf_window_get(DF_WINDOW_OTHER_SCREEN, &info) == DD_OK && at.x >= info.bounds.left &&
		    at.x < info.bounds.right && at.y >= info.bounds.top && at.y < info.bounds.bottom)
		{
			return DF_WINDOW_OTHER_SCREEN;
		}
	}
	return DF_WINDOW_MAIN;
}

static ld_point window_client_origin(uint64_t window_key)
{
	pf_window_info info;
	if (pf_window_get(window_key, &info) == DD_OK)
	{
		return (ld_point){info.bounds.left, info.bounds.top};
	}
	return (ld_point){0, 0};
}

static dd_status send_input(uint64_t wkey, const pf_input* in)
{
	uint32_t res = 0;
	const dd_status status = pf_window_input(wkey, in, &res);
	return status == DD_OK && (res & (PF_INPUT_HANDLED | PF_INPUT_DEFERRED)) == 0 ? DD_REFUSED : status;
}

static bool send_pointer_input_to(uint64_t wkey, uint8_t kind, uint8_t button, uint8_t clicks, uint16_t mods,
                                  ld_point at_screen)
{
	const ld_point origin = window_client_origin(wkey);
	pf_input in;
	memset(&in, 0, sizeof in);
	in.kind = kind;
	in.button = button;
	in.clicks = clicks;
	in.mods = mods;
	in.at.x = at_screen.x - origin.x;
	in.at.y = at_screen.y - origin.y;
	return send_input(wkey, &in) == DD_OK;
}

static bool send_pointer_input(uint8_t kind, uint8_t button, uint8_t clicks, uint16_t mods, ld_point at_screen)
{
	return send_pointer_input_to(window_at_screen_point(at_screen), kind, button, clicks, mods, at_screen);
}

static ld_point pointer_now(const df_tutorial_player* p)
{
	const double t = player_now() - p->pointer_moved;
	if (p->pointer_seconds <= 0.0 || t >= p->pointer_seconds)
	{
		return p->pointer_to;
	}
	const double u = t / p->pointer_seconds > 0.0 ? t / p->pointer_seconds : 0.0;
	const double eased = u * u * (3.0 - 2.0 * u);
	return (ld_point){
		p->pointer_from.x + (int32_t)llround((double)(p->pointer_to.x - p->pointer_from.x) * eased),
		p->pointer_from.y + (int32_t)llround((double)(p->pointer_to.y - p->pointer_from.y) * eased),
	};
}

static void move_pointer(df_tutorial_player* p, bool show, ld_point to, double seconds)
{
	if (show)
	{
		p->pointer_from = p->pointer_shown ? pointer_now(p) : to;
		p->pointer_to = to;
		p->pointer_moved = player_now();
		p->pointer_seconds = p->pointer_shown ? seconds : 0.0;
		p->pointer_shown = true;
	}
	else
	{
		p->pointer_shown = false;
	}

	df_screen_recording* rec = df_frame_recording();
	if (rec != NULL)
	{
		df_screen_recording_pointer(rec, show, to, seconds);
	}
}

static void player_finish(df_tutorial_player* p, dd_string outcome_msg, bool ok)
{
	if (p->stage == DF_TUTORIAL_STAGE_FINISHED)
	{
		return;
	}
	p->stage = DF_TUTORIAL_STAGE_FINISHED;

	if (p->dragging)
	{
		p->dragging = false;
		p->drag_press_pending = false;
		/* Closing, the drag is dropped where it is, as releasing it would drop what it carries. */
		if (!df_app_is_closing())
		{
			(void)send_pointer_input_to(p->drag_window, PF_IN_POINTER_UP, PF_BUTTON_LEFT, 0, 0, p->dragged_to);
		}
	}

	player_say(p, outcome_msg);
	p->outcome.ok = ok;
	df_text_copy(dd_slice_of((uint8_t*)p->outcome.summary, sizeof p->outcome.summary), outcome_msg);
	move_pointer(p, false, (ld_point){0, 0}, 0.0);

	if (p->owns_recording && df_frame_recording() != NULL)
	{
		char rec_sum[DF_LINE_CAP];
		const dd_string s = df_frame_finish_recording(dd_slice_of((uint8_t*)rec_sum, sizeof rec_sum));
		player_say(p, s);
		(void)df_screen_recording_markers_path(df_cs(p->record_buf),
		                                       dd_slice_of((uint8_t*)p->outcome.markers, sizeof p->outcome.markers));
	}

	if (p->options.finished != NULL)
	{
		p->options.finished(p->options.finished_ctx, &p->outcome);
	}
}

/* ---- Snapshot-based anchor resolution ------------------------------------------------------------------------ */

static bool anchor_point(df_tutorial_player* p, const df_tutorial_anchor* anchor, ld_point* out_screen)
{
	ui_window* w = df_frame_window();
	if (w == NULL)
	{
		return false;
	}
	const ld_point origin = window_client_origin(DF_WINDOW_MAIN);

	if (anchor->kind == DF_TUTORIAL_ANCHOR_AT)
	{
		pf_window_info info;
		if (pf_window_get(DF_WINDOW_MAIN, &info) != DD_OK)
		{
			return false;
		}
		out_screen->x = origin.x + (int32_t)llround((double)info.size.width * anchor->x);
		out_screen->y = origin.y + (int32_t)llround((double)info.size.height * anchor->y);
		return true;
	}

	if (anchor->kind == DF_TUTORIAL_ANCHOR_PRESENTATION)
	{
		pf_window_info info;
		if (!pf_window_exists(DF_WINDOW_OTHER_SCREEN) || pf_window_get(DF_WINDOW_OTHER_SCREEN, &info) != DD_OK)
		{
			return false;
		}
		out_screen->x = info.bounds.left + (int32_t)llround((double)info.size.width * anchor->x);
		out_screen->y = info.bounds.top + (int32_t)llround((double)info.size.height * anchor->y);
		return true;
	}

	const bool browsing = p->vs->view_mode == DF_VIEW_TYPE_ITEMS;
	uint64_t tile_key = 0;
	if (anchor->kind == DF_TUTORIAL_ANCHOR_TILE)
	{
		if (!browsing)
		{
			return false;
		}
		const df_item* item = df_listing_find_by_name(&p->vs->listing, df_cs(anchor->name));
		if (item == NULL)
		{
			return false;
		}
		tile_key = item->key;
		df_frame_make_visible(tile_key);
	}

	dd_pack pack;
	memset(&pack, 0, sizeof pack);
	pack.alloc = df_alloc();
	const ui_snapshot* snap = NULL;
	if (ui_window_snapshot(w, &pack, &snap) != DD_OK || snap == NULL)
	{
		return false;
	}

	const ui_snapshot_node_list nodes = ui_snapshot_nodes(snap);
	bool found = false;
	ld_rect node_rc = {0, 0, 0, 0};

	for (size_t i = 0; i < nodes.len; ++i)
	{
		const ui_snapshot_node* n = &nodes.p[i];
		if (n->surface != 0 || n->width <= 0 || n->height <= 0)
		{
			continue;
		}

		bool match = false;
		switch (anchor->kind)
		{
		case DF_TUTORIAL_ANCHOR_ADDRESS: match = n->id == DF_TITLE_ADDRESS; break;
		case DF_TUTORIAL_ANCHOR_BUTTON: match = n->command == (uint32_t)anchor->command && n->id != 0; break;
		case DF_TUTORIAL_ANCHOR_TILE: match = n->key == tile_key && tile_key != 0; break;
		case DF_TUTORIAL_ANCHOR_SIDEBAR:
			match = n->id == 0 && dd_string_eq(ui_snapshot_string(snap, n->name), df_cs("sidebar"));
			break;
		case DF_TUTORIAL_ANCHOR_VIEW:
			match = n->id == 0 && dd_string_eq(ui_snapshot_string(snap, n->name), df_cs("items"));
			break;
		case DF_TUTORIAL_ANCHOR_TYPES: match = dd_string_eq(ui_snapshot_string(snap, n->name), df_cs("types")); break;
		case DF_TUTORIAL_ANCHOR_MAP: match = dd_string_eq(ui_snapshot_string(snap, n->name), df_cs("map")); break;
		case DF_TUTORIAL_ANCHOR_CALENDAR:
			match = dd_string_eq(ui_snapshot_string(snap, n->name), df_cs("calendar"));
			break;
		case DF_TUTORIAL_ANCHOR_ITEMS: match = dd_string_eq(ui_snapshot_string(snap, n->name), df_cs("listing")); break;
		case DF_TUTORIAL_ANCHOR_PREVIEW: match = dd_string_eq(ui_snapshot_string(snap, n->name), df_cs("media")); break;
		case DF_TUTORIAL_ANCHOR_MONTH:
		{
			char mbuf[16];
			snprintf(mbuf, sizeof mbuf, "%04d-%02d", anchor->year, anchor->month);
			match = dd_string_eq(ui_snapshot_string(snap, n->name), df_cs(mbuf));
			break;
		}
		case DF_TUTORIAL_ANCHOR_AT:
		case DF_TUTORIAL_ANCHOR_PRESENTATION: break;
		}

		if (match)
		{
			node_rc.left = n->x;
			node_rc.top = n->y;
			node_rc.right = n->x + n->width;
			node_rc.bottom = n->y + n->height;
			found = true;
			break;
		}
	}

	if (pack.allocated)
	{
		dd_block_free(&snap->block, pack.alloc);
	}

	if (!found)
	{
		return false;
	}

	if (anchor->kind == DF_TUTORIAL_ANCHOR_ADDRESS)
	{
		const int32_t w_px = node_rc.right - node_rc.left;
		const int32_t h_px = node_rc.bottom - node_rc.top;
		const int32_t dx = df_min_i32(w_px / 4, h_px * 4);
		out_screen->x = origin.x + node_rc.left + dx;
		out_screen->y = origin.y + (node_rc.top + node_rc.bottom) / 2;
		return true;
	}

	if (anchor->kind == DF_TUTORIAL_ANCHOR_TILE)
	{
		out_screen->x = origin.x + node_rc.left + (int32_t)llround((double)(node_rc.right - node_rc.left) * anchor->x);
		out_screen->y = origin.y + node_rc.top + (int32_t)llround((double)(node_rc.bottom - node_rc.top) * anchor->y);
		return true;
	}

	out_screen->x = origin.x + (node_rc.left + node_rc.right) / 2;
	out_screen->y = origin.y + (node_rc.top + node_rc.bottom) / 2;
	return true;
}

static void player_hover(df_tutorial_player* p)
{
	if (p->dragging)
	{
		if (p->drag_press_pending)
		{
			return;
		}
		const ld_point at = pointer_now(p);
		if (at.x != p->dragged_to.x || at.y != p->dragged_to.y)
		{
			(void)send_pointer_input_to(p->drag_window, PF_IN_POINTER_MOVE, PF_BUTTON_LEFT, 0, 0, at);
			p->dragged_to = at;
		}
		return;
	}

	if (p->pointer_shown)
	{
		const ld_point at = pointer_now(p);
		const uint64_t wkey = window_at_screen_point(at);
		if (wkey != DF_WINDOW_MAIN)
		{
			if (!p->has_hovered_elsewhere || p->hovered_elsewhere.x != at.x || p->hovered_elsewhere.y != at.y)
			{
				(void)send_pointer_input(PF_IN_POINTER_MOVE, PF_BUTTON_LEFT, 0, 0, at);
				p->hovered_elsewhere = at;
				p->has_hovered_elsewhere = true;
			}
		}
		else
		{
			if (p->has_hovered_elsewhere)
			{
				(void)send_pointer_input(PF_IN_POINTER_LEAVE, PF_BUTTON_LEFT, 0, 0, p->hovered_elsewhere);
				p->has_hovered_elsewhere = false;
			}
			if (!p->has_hovered || p->hovered.x != at.x || p->hovered.y != at.y)
			{
				(void)send_pointer_input(PF_IN_POINTER_MOVE, PF_BUTTON_LEFT, 0, 0, at);
				p->hovered = at;
				p->has_hovered = true;
			}
		}
	}
}

static void player_click(df_tutorial_player* p, bool twice, uint16_t mods)
{
	df_screen_recording* rec = df_frame_recording();
	if (rec != NULL && p->pointer_shown)
	{
		df_screen_recording_click(rec);
	}

	if (!p->has_pointed)
	{
		++p->outcome.missed;
		player_say(p, df_cs("a click with the pointer on nothing does nothing"));
		return;
	}

	(void)send_pointer_input(PF_IN_POINTER_MOVE, PF_BUTTON_LEFT, 0, mods, p->pointer_to);
	(void)send_pointer_input(PF_IN_POINTER_DOWN, PF_BUTTON_LEFT, 1, mods, p->pointer_to);
	(void)send_pointer_input(PF_IN_POINTER_UP, PF_BUTTON_LEFT, 0, mods, p->pointer_to);

	if (twice)
	{
		(void)send_pointer_input(PF_IN_POINTER_DOWN, PF_BUTTON_LEFT, 2, mods, p->pointer_to);
		(void)send_pointer_input(PF_IN_POINTER_UP, PF_BUTTON_LEFT, 0, mods, p->pointer_to);
	}

	(void)send_pointer_input(PF_IN_POINTER_MOVE, PF_BUTTON_LEFT, 0, mods, p->pointer_to);
}

static void player_right_click(df_tutorial_player* p, uint16_t mods)
{
	df_screen_recording* rec = df_frame_recording();
	if (rec != NULL && p->pointer_shown)
	{
		df_screen_recording_click(rec);
	}

	if (!p->has_pointed || !send_pointer_input(PF_IN_POINTER_MOVE, PF_BUTTON_LEFT, 0, mods, p->pointer_to))
	{
		++p->outcome.missed;
		player_say(p, p->has_pointed ? df_cs("the window took no right-click")
		                             : df_cs("a right-click with the pointer on nothing does nothing"));
		return;
	}

	(void)send_pointer_input(PF_IN_POINTER_DOWN, PF_BUTTON_RIGHT, 1, mods, p->pointer_to);
	(void)send_pointer_input(PF_IN_POINTER_UP, PF_BUTTON_RIGHT, 0, mods, p->pointer_to);
}

static void player_wheel(df_tutorial_player* p, int32_t notches)
{
	if (!p->has_pointed)
	{
		++p->outcome.missed;
		player_say(p, df_cs("a wheel turned with the pointer on nothing does nothing"));
		return;
	}

	const uint64_t wkey = window_at_screen_point(p->pointer_to);
	const ld_point origin = window_client_origin(wkey);
	pf_input in;
	memset(&in, 0, sizeof in);
	in.kind = PF_IN_WHEEL;
	in.at.x = p->pointer_to.x - origin.x;
	in.at.y = p->pointer_to.y - origin.y;
	in.dy = notches * wheel_detent;
	const dd_status status = send_input(wkey, &in);
	if (status != DD_OK)
	{
		++p->outcome.missed;
		player_say(p, df_cs(status == DD_LIMIT ? "the input queue was full" : "the window took no turn of the wheel"));
	}
}

static void player_key(uint16_t key, uint16_t mods)
{
	pf_input in;
	memset(&in, 0, sizeof in);
	in.kind = PF_IN_KEY_DOWN;
	in.key = key;
	in.mods = mods;
	(void)pf_window_input(DF_WINDOW_MAIN, &in, NULL);
	in.kind = PF_IN_KEY_UP;
	(void)pf_window_input(DF_WINDOW_MAIN, &in, NULL);
}

static bool player_is_settled(void)
{
	df_index_state* idx = df_app_index();
	if (idx == NULL)
	{
		return true;
	}
	return sys_atomic_load_u32(&idx->fully_loaded) != 0 && sys_atomic_load_u32(&idx->scanning_items) == 0 &&
	       sys_atomic_load_u32(&idx->searching) == 0 && sys_atomic_load_u32(&idx->indexing) == 0 &&
	       sys_atomic_load_u32(&idx->thumbnailing_items) == 0 && df_loading_media_read() == 0;
}

static const df_tutorial_step* current_step(const df_tutorial_player* p)
{
	const df_array* steps = NULL;
	if (p->stage == DF_TUTORIAL_STAGE_SETTING_SCENE)
	{
		steps = &p->script.scene;
	}
	else if (p->stage == DF_TUTORIAL_STAGE_BEATS && p->beat < p->script.beats.count)
	{
		const df_tutorial_beat* b = (const df_tutorial_beat*)df_array_at(&p->script.beats, p->beat);
		steps = &b->steps;
	}
	if (steps == NULL || p->step >= steps->count)
	{
		return NULL;
	}
	return (const df_tutorial_step*)df_array_at(steps, p->step);
}

static void report_missing_step_item(df_tutorial_player* p, int32_t line, dd_string item)
{
	++p->outcome.missed;
	char msg[DF_LINE_CAP];
	const dd_slice_u8 out = dd_slice_of(msg, sizeof msg);
	(void)snprintf(msg, sizeof msg, "line %d: ", line);
	(void)df_text_append(out, item);
	(void)df_text_append(out, df_cs(" is not shown"));
	player_say(p, df_cs(msg));
}

static void report_list_step(df_tutorial_player* p, int32_t line)
{
	enum
	{
		MOST = 40
	};
	char shown[DF_LINE_CAP];
	const dd_string mode = player_shown(p, dd_slice_of(shown, sizeof shown));
	char msg[DF_MESSAGE_CAP];
	const dd_slice_u8 out = dd_slice_of(msg, sizeof msg);
	(void)snprintf(msg, sizeof msg, "line %d: ", line);
	(void)df_text_append(out, mode);
	const size_t prefix_len = df_text_append(out, df_cs("; in view: ")).len;
	size_t count = 0;
	if (p->vs->view_mode == DF_VIEW_TYPE_ITEMS)
	{
		for (size_t i = 0; i < p->vs->listing.order.count; ++i)
		{
			const uint32_t idx = *(const uint32_t*)df_array_at(&p->vs->listing.order, i);
			const df_item* item = (const df_item*)df_array_at(&p->vs->listing.items, idx);
			if (count++ < MOST)
			{
				if (df_cs(msg).len > prefix_len)
				{
					(void)df_text_append(out, df_cs(", "));
				}
				(void)df_text_append(out, item->name);
			}
		}
	}
	if (df_cs(msg).len == prefix_len)
	{
		(void)df_text_append(out, df_cs("nothing"));
	}
	if (count > MOST)
	{
		char more[64];
		(void)snprintf(more, sizeof more, " and %zu more", count - MOST);
		(void)df_text_append(out, df_cs(more));
	}
	player_say(p, df_cs(msg));
}

static void begin_step(df_tutorial_player* p, const df_tutorial_step* step)
{
	switch (step->kind)
	{
	case DF_TUTORIAL_STEP_CUE: break;
	case DF_TUTORIAL_STEP_WAIT: p->step_seconds = step->seconds; break;
	case DF_TUTORIAL_STEP_SETTLE: p->settled_since = -1.0; break;
	case DF_TUTORIAL_STEP_POINT:
	{
		ld_point at;
		if (anchor_point(p, &step->anchor, &at))
		{
			const double glide = step->seconds > 0.0 ? step->seconds : glide_seconds;
			p->step_seconds = p->pointer_shown ? glide : 0.0;
			p->pointed = step->anchor;
			p->has_pointed = true;
			move_pointer(p, true, at, glide);
		}
		else
		{
			report_missing_step_item(p, step->line,
			                         df_cs(step->anchor.kind == DF_TUTORIAL_ANCHOR_TILE
			                                   ? step->anchor.name
			                                   : "what the pointer is to go to"));
		}
		break;
	}
	case DF_TUTORIAL_STEP_HIDE:
		p->has_pointed = false;
		move_pointer(p, false, (ld_point){0, 0}, 0.0);
		break;
	case DF_TUTORIAL_STEP_CLICK:
	case DF_TUTORIAL_STEP_DOUBLE_CLICK:
	{
		const bool twice = step->kind == DF_TUTORIAL_STEP_DOUBLE_CLICK;
		p->step_seconds = twice ? double_click_seconds : click_seconds;
		player_click(p, twice, step->mods);
		break;
	}
	case DF_TUTORIAL_STEP_RIGHT_CLICK:
		p->step_seconds = click_seconds;
		player_right_click(p, step->mods);
		break;
	case DF_TUTORIAL_STEP_DRAG:
	{
		ld_point to;
		if (!p->has_pointed || !p->pointer_shown)
		{
			++p->outcome.missed;
			char msg[DF_LINE_CAP];
			snprintf(msg, sizeof msg, "line %d: a drag starts where the pointer is, which is on nothing", step->line);
			player_say(p, df_cs(msg));
		}
		else if (anchor_point(p, &step->anchor, &to))
		{
			/* The platform queues this press while the view's timer callback is running. */
			p->drag_window = window_at_screen_point(p->pointer_to);
			(void)send_pointer_input_to(p->drag_window, PF_IN_POINTER_DOWN, PF_BUTTON_LEFT, 1, step->mods,
			                            p->pointer_to);
			const double glide = step->seconds > 0.0 ? step->seconds : glide_seconds;
			p->dragging = true;
			p->drag_press_pending = true;
			p->dragged_to = p->pointer_to;
			p->step_seconds = glide;
			p->pointed = step->anchor;
			p->has_pointed = true;
			move_pointer(p, true, to, glide);
		}
		else
		{
			report_missing_step_item(p, step->line,
			                         df_cs(step->anchor.kind == DF_TUTORIAL_ANCHOR_TILE ? step->anchor.name
			                                                                            : "what the drag is to go to"));
		}
		break;
	}
	case DF_TUTORIAL_STEP_WHEEL:
		p->step_seconds = key_seconds;
		player_wheel(p, step->notches);
		break;
	case DF_TUTORIAL_STEP_TEXT:
	{
		const dd_string txt = df_cs(step->text);
		p->step_seconds = (double)txt_utf8_count(txt) / typing_characters_per_second + typed_seconds;
		pf_input in;
		memset(&in, 0, sizeof in);
		in.kind = PF_IN_TEXT;
		in.text = txt;
		const dd_status status = send_input(DF_WINDOW_MAIN, &in);
		if (status != DD_OK)
		{
			++p->outcome.missed;
			char msg[DF_LINE_CAP];
			snprintf(msg, sizeof msg, "line %d: %s", step->line,
			         status == DD_LIMIT ? "the input queue was full" : "nothing took the keyboard's text");
			player_say(p, df_cs(msg));
		}
		break;
	}
	case DF_TUTORIAL_STEP_TYPE:
		df_toolbar_focus_search();
		df_toolbar_set_address_text(df_string_empty());
		p->typed = 0;
		p->step_seconds = (double)txt_utf8_count(df_cs(step->text)) / typing_characters_per_second + typed_seconds;
		break;
	case DF_TUTORIAL_STEP_KEY:
		p->step_seconds = key_seconds;
		player_key(step->key, step->mods);
		break;
	case DF_TUTORIAL_STEP_COMMAND:
		p->step_seconds = key_seconds;
		df_frame_invoke(step->command);
		break;
	case DF_TUTORIAL_STEP_OPEN:
	{
		p->step_seconds = open_seconds;
		const dd_allocator* alloc = df_alloc();
		df_search* const s = dd_alloc(alloc, sizeof *s);
		if (s == NULL)
		{
			++p->outcome.missed;
			player_say(p, df_cs("Could not open the tutorial search: no memory"));
			break;
		}
		df_search_init(s);
		if (step->text[0] == '\0')
		{
			(void)df_search_add_selector_text(s, df_cs(df_command_line_get()->folder_path));
		}
		else
		{
			(void)df_search_parse(df_cs(step->text), s);
		}
		df_view_state_open(p->vs, s, dd_view_string_make(NULL, 0));
		dd_free(alloc, s, sizeof *s);
		break;
	}
	case DF_TUTORIAL_STEP_SELECT:
		p->step_seconds = open_seconds;
		if (!df_view_state_select_by_name(p->vs, df_cs(step->text), (step->mods & PF_MOD_CTRL) != 0))
		{
			report_missing_step_item(p, step->line, df_cs(step->text));
		}
		break;
	case DF_TUTORIAL_STEP_TOOLTIPS: p->tooltips = step->on; break;
	case DF_TUTORIAL_STEP_LIST: report_list_step(p, step->line); break;
	}
}

static bool step_is_done(df_tutorial_player* p, const df_tutorial_step* step, double beat_time,
                         const df_tutorial_narration* narration)
{
	const double elapsed = player_now() - p->step_started;

	switch (step->kind)
	{
	case DF_TUTORIAL_STEP_CUE:
	{
		double at = 0.0;
		if (narration == NULL || !df_tutorial_narration_cue(narration, df_cs(step->text), &at))
		{
			return true;
		}
		return beat_time >= at;
	}
	case DF_TUTORIAL_STEP_SETTLE:
	{
		const double limit = p->stage == DF_TUTORIAL_STAGE_SETTING_SCENE ? scene_settle_limit_seconds
		                                                                 : settle_limit_seconds;
		if (!player_is_settled())
		{
			p->settled_since = -1.0;
		}
		else if (p->settled_since < 0.0)
		{
			p->settled_since = player_now();
		}
		if (p->settled_since >= 0.0 && player_now() - p->settled_since >= settle_quiet_seconds)
		{
			return true;
		}
		if (elapsed >= limit)
		{
			char msg[DF_LINE_CAP];
			if (step->line > 0)
			{
				snprintf(msg, sizeof msg, "line %d: still busy after %.0f s; going on", step->line, limit);
			}
			else
			{
				snprintf(msg, sizeof msg, "the scene: still busy after %.0f s; going on", limit);
			}
			player_say(p, df_cs(msg));
			return true;
		}
		return false;
	}
	case DF_TUTORIAL_STEP_TYPE:
	{
		const dd_string text = df_cs(step->text);
		const size_t due = (size_t)(elapsed * typing_characters_per_second) + 1;
		size_t end = 0;
		for (size_t t = 0; end < text.len && t < due; ++t)
		{
			end = txt_utf8_next(text, end);
		}
		if (end != p->typed)
		{
			p->typed = end;
			df_toolbar_set_address_text((dd_string){text.p, end});
		}
		return p->typed >= text.len && elapsed >= p->step_seconds;
	}
	case DF_TUTORIAL_STEP_DRAG:
		if (p->drag_press_pending)
		{
			pf_requests requests;
			p->drag_press_pending = false;
			if (pf_window_requests(p->drag_window, &requests) != DD_OK || !requests.capture)
			{
				p->dragging = false;
				++p->outcome.missed;
				char msg[DF_LINE_CAP];
				snprintf(msg, sizeof msg, "line %d: the window took no press to drag", step->line);
				player_say(p, df_cs(msg));
				(void)send_pointer_input_to(p->drag_window, PF_IN_POINTER_UP, PF_BUTTON_LEFT, 0, step->mods,
				                            p->dragged_to);
				return true;
			}
		}
		if (elapsed < p->step_seconds)
		{
			return false;
		}
		if (p->dragging)
		{
			p->dragging = false;
			(void)send_pointer_input_to(p->drag_window, PF_IN_POINTER_MOVE, PF_BUTTON_LEFT, 0, step->mods,
			                            p->pointer_to);
			(void)send_pointer_input_to(p->drag_window, PF_IN_POINTER_UP, PF_BUTTON_LEFT, 0, step->mods, p->pointer_to);
		}
		return true;
	case DF_TUTORIAL_STEP_WAIT:
	case DF_TUTORIAL_STEP_HIDE:
	case DF_TUTORIAL_STEP_CLICK:
	case DF_TUTORIAL_STEP_DOUBLE_CLICK:
	case DF_TUTORIAL_STEP_RIGHT_CLICK:
	case DF_TUTORIAL_STEP_WHEEL:
	case DF_TUTORIAL_STEP_TEXT:
	case DF_TUTORIAL_STEP_KEY:
	case DF_TUTORIAL_STEP_COMMAND:
	case DF_TUTORIAL_STEP_OPEN:
	case DF_TUTORIAL_STEP_SELECT:
	case DF_TUTORIAL_STEP_TOOLTIPS:
	case DF_TUTORIAL_STEP_LIST: return elapsed >= p->step_seconds;
	case DF_TUTORIAL_STEP_POINT:
		if (elapsed < p->step_seconds)
		{
			return false;
		}
		player_hover(p);
		return true;
	}
	return true;
}

static bool run_steps(df_tutorial_player* p, const df_array* steps, double beat_time,
                      const df_tutorial_narration* narration)
{
	while (p->step < steps->count)
	{
		const df_tutorial_step* step = (const df_tutorial_step*)df_array_at(steps, p->step);
		if (!p->step_begun)
		{
			p->step_begun = true;
			p->step_started = player_now();
			p->step_seconds = 0.0;
			begin_step(p, step);
			if (p->drag_press_pending)
			{
				return false;
			}
		}
		if (p->stage == DF_TUTORIAL_STAGE_FINISHED || !step_is_done(p, step, beat_time, narration))
		{
			return false;
		}
		++p->step;
		p->step_begun = false;
	}
	return true;
}

/* ---- Async script loading ------------------------------------------------------------------------------------ */

/* One block from the player to the worker and back: the script to read, and what the worker read, so the worker has
   nothing to allocate before it answers. */
typedef struct tutorial_load
{
	tutorial_load_guard* guard;
	char path[DF_PATH_CAP];
	char text[DF_MESSAGE_CAP];
	df_tutorial_script script;
	df_array narration; /* df_tutorial_narration, one a beat */
	char failure[DF_LINE_CAP];
} tutorial_load;

static dd_string read_script_file(dd_string path, dd_slice_u8 out)
{
	if (out.len == 0)
	{
		return df_string_empty();
	}
	size_t size = 0;
	if (sys_file_read_all(path, dd_slice_u8_make(out.p, out.len - 1), &size, NULL) != DD_OK || size == 0)
	{
		return df_string_empty();
	}
	out.p[size] = '\0';
	return dd_string_make(out.p, size);
}

static bool check_refused_list(const df_tutorial_player* p, const df_array* steps, size_t* out_refused)
{
	if (p->options.refusal == NULL)
	{
		return false;
	}
	df_command pointed_at = DF_CMD_NONE;
	for (size_t i = 0; i < steps->count; ++i)
	{
		const df_tutorial_step* step = (const df_tutorial_step*)df_array_at(steps, i);
		df_command runs = DF_CMD_NONE;
		if (step->kind == DF_TUTORIAL_STEP_COMMAND)
		{
			runs = step->command;
		}
		else if (step->kind == DF_TUTORIAL_STEP_POINT)
		{
			pointed_at = step->anchor.kind == DF_TUTORIAL_ANCHOR_BUTTON ? step->anchor.command : DF_CMD_NONE;
		}
		else if (step->kind == DF_TUTORIAL_STEP_CLICK || step->kind == DF_TUTORIAL_STEP_DOUBLE_CLICK)
		{
			runs = pointed_at;
		}
		if (runs == DF_CMD_NONE)
		{
			continue;
		}
		char why_buf[DF_LINE_CAP];
		const dd_string why = p->options.refusal(p->options.refusal_ctx, runs,
		                                         dd_slice_of((uint8_t*)why_buf, sizeof why_buf));
		if (why.len > 0)
		{
			char msg[DF_LINE_CAP];
			snprintf(msg, sizeof msg, "line %d: %.*s", step->line, (int)why.len, (const char*)why.p);
			player_say(p, df_cs(msg));
			++(*out_refused);
		}
	}
	return *out_refused > 0;
}

static void tutorial_load_release(void* block)
{
	tutorial_load* res = (tutorial_load*)block;
	df_tutorial_script_free(&res->script);
	for (size_t i = 0; i < res->narration.count; ++i)
	{
		df_tutorial_narration* n = (df_tutorial_narration*)df_array_at(&res->narration, i);
		df_tutorial_narration_free(n);
	}
	df_array_free(&res->narration);
	df_shared_release(&res->guard->shared);
	dd_free(df_alloc(), res, sizeof *res);
}

static void on_script_loaded_ui(void* block)
{
	tutorial_load* res = (tutorial_load*)block;
	df_tutorial_player* p = res->guard->player;

	if (p != NULL && sys_atomic_load_u32(&p->alive) != 0 && p->stage == DF_TUTORIAL_STAGE_LOADING)
	{
		if (res->failure[0] != '\0')
		{
			player_finish(p, df_cs(res->failure), false);
		}
		else if (res->script.problems.count > 0)
		{
			for (size_t i = 0; i < res->script.problems.count; ++i)
			{
				const df_tutorial_line_msg* m = (const df_tutorial_line_msg*)df_array_at(&res->script.problems, i);
				player_say(p, df_cs(m->text));
			}
			char msg[DF_LINE_CAP];
			snprintf(msg, sizeof msg, "Not played: %zu lines could not be read", res->script.problems.count);
			player_finish(p, df_cs(msg), false);
		}
		else
		{
			size_t refused = 0;
			(void)check_refused_list(p, &res->script.scene, &refused);
			for (size_t i = 0; i < res->script.beats.count; ++i)
			{
				const df_tutorial_beat* b = (const df_tutorial_beat*)df_array_at(&res->script.beats, i);
				(void)check_refused_list(p, &b->steps, &refused);
			}
			if (refused > 0)
			{
				char msg[DF_LINE_CAP];
				snprintf(msg, sizeof msg, "Not played: %zu steps run commands this session may not", refused);
				player_finish(p, df_cs(msg), false);
			}
			else if (p->options.steps_only)
			{
				if (res->script.beats.count > 0)
				{
					player_finish(p, df_cs("Steps are not narrated: say starts a beat, which only tutorial_run plays"),
					              false);
				}
				else
				{
					df_tutorial_script_free(&p->script);
					p->script = res->script;
					df_tutorial_script_init(&res->script);
					player_enter(p, DF_TUTORIAL_STAGE_SETTING_SCENE);
				}
			}
			else if (res->script.beats.count == 0)
			{
				player_finish(p, df_cs("Tutorial not played: it says nothing - a beat starts with say"), false);
			}
			else
			{
				df_tutorial_script_free(&p->script);
				p->script = res->script;
				df_tutorial_script_init(&res->script);
				df_array_free(&p->narration);
				p->narration = res->narration;
				df_array_init(&res->narration, sizeof(df_tutorial_narration));

				df_tutorial_step settle;
				memset(&settle, 0, sizeof settle);
				settle.kind = DF_TUTORIAL_STEP_SETTLE;
				df_tutorial_step* head = (df_tutorial_step*)df_array_insert(&p->script.scene, 0);
				if (head != NULL)
				{
					*head = settle;
				}
				df_tutorial_step* tail = (df_tutorial_step*)df_array_push(&p->script.scene);
				if (tail != NULL)
				{
					*tail = settle;
				}

				double spoken = 0.0;
				int32_t measured = 0;
				for (size_t i = 0; i < p->narration.count; ++i)
				{
					const df_tutorial_narration* n = (const df_tutorial_narration*)df_array_at(&p->narration, i);
					spoken += n->seconds;
					if (n->measured)
					{
						++measured;
					}
				}
				char msg[DF_LINE_CAP];
				snprintf(msg, sizeof msg, "Tutorial: %zu beats, %.1f s of narration, %d of them voiced",
				         p->script.beats.count, spoken, measured);
				player_say(p, df_cs(msg));
				player_enter(p, DF_TUTORIAL_STAGE_WAITING_FOR_WINDOW);
			}
		}
	}

	tutorial_load_release(res);
}

static void narration_folder(dd_string path, dd_slice_u8 out)
{
	const dd_string parent = sys_path_folder(path);
	const dd_string stem = df_path_stem(path);
	uint8_t base[DF_PATH_CAP];
	const dd_string dir = df_path_combine(parent, df_cs("narration"), dd_slice_of(base, sizeof base));
	if (dir.len > 0)
	{
		(void)df_path_combine(dir, stem, out);
	}
}

static bool read_beat_timing(dd_string folder, const df_tutorial_beat* beat, dd_slice_u8 buffer,
                             df_tutorial_narration* out)
{
	char name[256];
	(void)snprintf(name, sizeof name, "%s.timing", beat->id);
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = df_path_combine(folder, df_cs(name), dd_slice_of(path_buf, sizeof path_buf));
	if (path.len == 0)
	{
		return false;
	}
	const dd_string timing = read_script_file(path, buffer);
	return timing.len > 0 && df_parse_tutorial_timing(timing, out);
}

static void load_script_worker(void* block)
{
	tutorial_load* res = (tutorial_load*)block;

	const dd_slice_u8 file_buf = dd_slice_of(res->text, sizeof res->text);
	const dd_string text = res->text[0] != '\0' ? df_cs(res->text) : read_script_file(df_cs(res->path), file_buf);

	if (text.len == 0)
	{
		if (res->path[0] != '\0')
		{
			const dd_slice_u8 out = dd_slice_of(res->failure, sizeof res->failure);
			(void)df_text_copy(out, df_cs("Tutorial not played: "));
			(void)df_text_append(out, df_cs(res->path));
			(void)df_text_append(out, df_cs(" could not be read"));
		}
		else
		{
			df_text_copy(dd_slice_of((uint8_t*)res->failure, sizeof res->failure),
			             df_cs("Nothing to play: the script is empty"));
		}
	}
	else
	{
		bool refused = false;
		res->script = parse_tutorial_script(text, &refused);
		if (refused)
		{
			(void)df_text_copy(dd_slice_of(res->failure, sizeof res->failure), df_cs("Tutorial not played: no memory"));
		}
		char voices_buf[DF_PATH_CAP];
		voices_buf[0] = '\0';
		if (res->path[0] != '\0')
		{
			narration_folder(df_cs(res->path), dd_slice_of(voices_buf, sizeof voices_buf));
		}

		for (size_t i = 0; i < res->script.beats.count; ++i)
		{
			const df_tutorial_beat* b = (const df_tutorial_beat*)df_array_at(&res->script.beats, i);
			df_tutorial_narration n = {0};
			const bool got_timing = voices_buf[0] != '\0' && read_beat_timing(df_cs(voices_buf), b, file_buf, &n);
			if (!got_timing)
			{
				n = df_estimate_tutorial_narration(df_cs(b->narration));
			}
			/* A beat plays with its narration, so a beat without one is not played at all. */
			df_tutorial_narration* slot = (df_tutorial_narration*)df_array_push(&res->narration);
			if (slot == NULL)
			{
				df_tutorial_narration_free(&n);
				df_text_copy(dd_slice_of((uint8_t*)res->failure, sizeof res->failure),
				             df_cs("Tutorial not played: no memory"));
				break;
			}
			*slot = n;
		}
	}

	/* Refused, the load is released: the tutorial is not played, and the close stops it. */
	(void)df_ui_post_owned(on_script_loaded_ui, res, tutorial_load_release);
}

df_tutorial_player* df_tutorial_player_create(df_view_state* vs, const df_tutorial_options* options)
{
	if (vs == NULL || options == NULL)
	{
		return NULL;
	}
	const dd_allocator* alloc = df_alloc();
	df_tutorial_player* p = (df_tutorial_player*)dd_alloc(alloc, sizeof *p);
	if (p == NULL)
	{
		return NULL;
	}

	memset(p, 0, sizeof *p);
	p->alloc = alloc;
	p->vs = vs;
	p->options = *options;
	p->options.script = df_text_copy(dd_slice_of((uint8_t*)p->script_buf, sizeof p->script_buf), options->script);
	p->options.text = df_text_copy(dd_slice_of((uint8_t*)p->text_buf, sizeof p->text_buf), options->text);
	p->options.record = df_text_copy(dd_slice_of((uint8_t*)p->record_buf, sizeof p->record_buf), options->record);
	df_tutorial_outcome_init(&p->outcome);
	df_tutorial_script_init(&p->script);
	df_array_init(&p->narration, sizeof(df_tutorial_narration));
	p->stage = DF_TUTORIAL_STAGE_LOADING;
	p->started = player_now();
	p->settled_since = -1.0;
	sys_atomic_store_u32(&p->alive, 1u);
	/* Counted from here, as df_tutorial_player_destroy uncounts whatever it destroys. */
	sys_atomic_add_u32(&g_active_tutorial_players, 1u);

	tutorial_load_guard* guard = (tutorial_load_guard*)df_shared_alloc(sizeof *guard, DF_SHARED_TUTORIAL_LOAD_GUARD,
	                                                                   NULL);
	if (guard == NULL)
	{
		df_tutorial_player_destroy(p);
		return NULL;
	}
	guard->player = p;
	p->load_guard = &guard->shared;

	if (!options->steps_only)
	{
		if (p->script_buf[0] == '\0')
		{
			player_say(p, df_cs("Tutorial"));
		}
		else
		{
			char msg[DF_PATH_CAP + 32];
			snprintf(msg, sizeof msg, "Tutorial %s", p->script_buf);
			player_say(p, df_cs(msg));
		}
	}

	tutorial_load* load = (tutorial_load*)dd_alloc(alloc, sizeof *load);
	if (load == NULL)
	{
		player_finish(p, df_cs("Tutorial not played: no memory"), false);
		return p;
	}
	memset(load, 0, sizeof *load);
	df_shared_retain(&guard->shared);
	load->guard = guard;
	df_tutorial_script_init(&load->script);
	df_array_init(&load->narration, sizeof(df_tutorial_narration));
	df_path_copy(dd_slice_of((uint8_t*)load->path, sizeof load->path), df_cs(p->script_buf));
	df_text_copy(dd_slice_of((uint8_t*)load->text, sizeof load->text), df_cs(p->text_buf));
	if (df_async_post_owned(DF_QUEUE_WORK, load_script_worker, load, tutorial_load_release) != DD_OK)
	{
		player_finish(p, df_cs("Tutorial not played: worker queue unavailable"), false);
	}

	return p;
}

void df_tutorial_player_destroy(df_tutorial_player* p)
{
	if (p == NULL)
	{
		return;
	}
	sys_atomic_store_u32(&p->alive, 0u);
	if (p->load_guard != NULL)
	{
		((tutorial_load_guard*)p->load_guard)->player = NULL;
		df_shared_release(p->load_guard);
	}
	sys_atomic_add_u32(&g_active_tutorial_players, UINT32_MAX);

	df_tutorial_outcome_free(&p->outcome);
	df_tutorial_script_free(&p->script);
	for (size_t i = 0; i < p->narration.count; ++i)
	{
		df_tutorial_narration* n = (df_tutorial_narration*)df_array_at(&p->narration, i);
		df_tutorial_narration_free(n);
	}
	df_array_free(&p->narration);
	dd_free(p->alloc, p, sizeof *p);
}

void df_tutorial_player_tick(df_tutorial_player* p)
{
	if (p == NULL || p->stage == DF_TUTORIAL_STAGE_LOADING || p->stage == DF_TUTORIAL_STAGE_FINISHED)
	{
		return;
	}

	const bool dialog_is_open = df_dialog_is_open();
	if (dialog_is_open && p->options.steps_only && !p->ticking)
	{
		player_finish(
			p,
			df_cs(
				"A dialog or menu opened, which the steps cannot see past: answer it with dialog_respond or menu_respond"),
			true);
		return;
	}

	if (p->ticking || dialog_is_open)
	{
		if (!p->waiting)
		{
			p->waiting = true;
			const df_tutorial_step* st = current_step(p);
			char msg[DF_LINE_CAP];
			if (st != NULL)
			{
				snprintf(msg, sizeof msg,
				         "line %d: a dialog or menu is open, which a script cannot close; it waits until it is closed",
				         st->line);
			}
			else
			{
				snprintf(
					msg, sizeof msg,
					"the tutorial: a dialog or menu is open, which a script cannot close; it waits until it is closed");
			}
			player_say(p, df_cs(msg));
		}
		return;
	}

	p->waiting = false;
	p->ticking = true;

	if (p->owns_recording && df_frame_recording() != NULL && df_screen_recording_is_finished(df_frame_recording()))
	{
		p->ticking = false;
		player_finish(p, df_cs("Tutorial stopped: the recording ended"), false);
		return;
	}

	switch (p->stage)
	{
	case DF_TUTORIAL_STAGE_WAITING_FOR_WINDOW:
	{
		pf_window_info info;
		if (df_frame_is_open() && pf_window_get(DF_WINDOW_MAIN, &info) == DD_OK && info.visible &&
		    player_now() - p->stage_started > 0.5)
		{
			df_frame_focus_view();
			player_enter(p, DF_TUTORIAL_STAGE_SETTING_SCENE);
		}
		break;
	}
	case DF_TUTORIAL_STAGE_SETTING_SCENE:
		if (run_steps(p, &p->script.scene, player_now() - p->stage_started, NULL))
		{
			if (p->options.steps_only)
			{
				char msg[DF_LINE_CAP];
				if (p->outcome.missed == 0)
				{
					snprintf(msg, sizeof msg, "Done: %zu steps", p->script.scene.count);
				}
				else
				{
					snprintf(msg, sizeof msg, "Done, but %d of %zu steps found nothing to act on", p->outcome.missed,
					         p->script.scene.count);
				}
				player_finish(p, df_cs(msg), p->outcome.missed == 0);
				break;
			}
			player_enter(p, DF_TUTORIAL_STAGE_STARTING_RECORDING);
		}
		break;
	case DF_TUTORIAL_STAGE_STARTING_RECORDING:
	{
		if (p->record_buf[0] == '\0')
		{
			player_say(p, df_cs("Rehearsing: nothing is recorded"));
			p->film_started = player_now();
			player_enter(p, DF_TUTORIAL_STAGE_LEAD_IN);
			break;
		}
		if (df_frame_recording() == NULL)
		{
			df_screen_recording_request req;
			memset(&req, 0, sizeof req);
			req.window = DF_WINDOW_MAIN;
			req.path = df_cs(p->record_buf);
			req.frame_rate = DF_SCREEN_RECORDING_FRAME_RATE;
			req.draw_pointer = false;
			req.present_window = true;
			char why_buf[DF_LINE_CAP];
			const dd_string why = df_frame_start_recording(&req, dd_slice_of((uint8_t*)why_buf, sizeof why_buf));
			if (why.len > 0)
			{
				char msg[DF_LINE_CAP];
				snprintf(msg, sizeof msg, "Tutorial not recorded: %.*s", (int)why.len, (const char*)why.p);
				player_finish(p, df_cs(msg), false);
				break;
			}
			p->owns_recording = true;
			df_text_copy(dd_slice_of((uint8_t*)p->outcome.movie, sizeof p->outcome.movie), df_cs(p->record_buf));
			if (p->pointer_shown && df_frame_recording() != NULL)
			{
				df_screen_recording_pointer(df_frame_recording(), true, p->pointer_to, 0.0);
			}
		}
		const double el = df_screen_recording_elapsed(df_frame_recording());
		if (el >= 0.0)
		{
			p->film_started = player_now() - el;
			player_enter(p, DF_TUTORIAL_STAGE_LEAD_IN);
		}
		break;
	}
	case DF_TUTORIAL_STAGE_LEAD_IN:
		if (player_now() - p->stage_started >= lead_in_seconds)
		{
			player_enter(p, DF_TUTORIAL_STAGE_BEATS);
			p->beat = 0;
			p->beat_started = player_now();
			const df_tutorial_beat* b0 = (const df_tutorial_beat*)df_array_at(&p->script.beats, 0);
			const double t = player_now() - p->film_started;
			df_tutorial_beat_time* bt = (df_tutorial_beat_time*)df_array_push(&p->outcome.beats);
			if (bt != NULL)
			{
				df_text_copy(dd_slice_of((uint8_t*)bt->id, sizeof bt->id), df_cs(b0->id));
				bt->seconds = t;
			}
			if (df_frame_recording() != NULL)
			{
				df_screen_recording_mark(df_frame_recording(), df_cs(b0->id));
			}
			char shown_buf[DF_LINE_CAP];
			const dd_string sh = player_shown(p, dd_slice_of((uint8_t*)shown_buf, sizeof shown_buf));
			char msg[DF_LINE_CAP];
			snprintf(msg, sizeof msg, "%8.2f  %-14s %.*s", t, b0->id, (int)sh.len,
			         sh.p != NULL ? (const char*)sh.p : "");
			player_say(p, df_cs(msg));
		}
		break;
	case DF_TUTORIAL_STAGE_BEATS:
		if (p->beat < p->script.beats.count)
		{
			const double beat_time = player_now() - p->beat_started;
			const df_tutorial_beat* b = (const df_tutorial_beat*)df_array_at(&p->script.beats, p->beat);
			const df_tutorial_narration* n = (const df_tutorial_narration*)df_array_at(&p->narration, p->beat);
			const double spoken = n != NULL ? n->seconds : 0.0;
			if (run_steps(p, &b->steps, beat_time, n) && beat_time >= spoken + beat_gap_seconds)
			{
				if (++p->beat >= p->script.beats.count)
				{
					const double t = player_now() - p->film_started;
					char shown_buf[DF_LINE_CAP];
					const dd_string sh = player_shown(p, dd_slice_of((uint8_t*)shown_buf, sizeof shown_buf));
					char msg[DF_LINE_CAP];
					snprintf(msg, sizeof msg, "%8.2f  %-14s %.*s", t, "(end)", (int)sh.len,
					         sh.p != NULL ? (const char*)sh.p : "");
					player_say(p, df_cs(msg));
					player_enter(p, DF_TUTORIAL_STAGE_LEAD_OUT);
					break;
				}
				p->step = 0;
				p->step_begun = false;
				p->beat_started = player_now();
				const df_tutorial_beat* nb = (const df_tutorial_beat*)df_array_at(&p->script.beats, p->beat);
				const double t = player_now() - p->film_started;
				df_tutorial_beat_time* bt = (df_tutorial_beat_time*)df_array_push(&p->outcome.beats);
				if (bt != NULL)
				{
					df_text_copy(dd_slice_of((uint8_t*)bt->id, sizeof bt->id), df_cs(nb->id));
					bt->seconds = t;
				}
				if (df_frame_recording() != NULL)
				{
					df_screen_recording_mark(df_frame_recording(), df_cs(nb->id));
				}
				char shown_buf[DF_LINE_CAP];
				const dd_string sh = player_shown(p, dd_slice_of((uint8_t*)shown_buf, sizeof shown_buf));
				char msg[DF_LINE_CAP];
				snprintf(msg, sizeof msg, "%8.2f  %-14s %.*s", t, nb->id, (int)sh.len,
				         sh.p != NULL ? (const char*)sh.p : "");
				player_say(p, df_cs(msg));
			}
		}
		break;
	case DF_TUTORIAL_STAGE_LEAD_OUT:
		if (player_now() - p->stage_started >= lead_out_seconds)
		{
			p->outcome.film_seconds = player_now() - p->film_started;
			char msg[DF_LINE_CAP];
			if (p->outcome.missed == 0)
			{
				snprintf(msg, sizeof msg, "Tutorial finished: %zu beats, a film of %.1f s", p->script.beats.count,
				         p->outcome.film_seconds);
			}
			else
			{
				snprintf(msg, sizeof msg,
				         "Tutorial finished: %zu beats, a film of %.1f s; %d steps found nothing to act on",
				         p->script.beats.count, p->outcome.film_seconds, p->outcome.missed);
			}
			player_finish(p, df_cs(msg), true);
		}
		break;
	case DF_TUTORIAL_STAGE_LOADING:
	case DF_TUTORIAL_STAGE_FINISHED: break;
	}

	p->ticking = false;
	if (p->stage != DF_TUTORIAL_STAGE_FINISHED)
	{
		player_hover(p);
	}
}

bool df_tutorial_player_shows_tooltips(const df_tutorial_player* p)
{
	return p != NULL && p->tooltips;
}

bool df_tutorial_player_is_finished(const df_tutorial_player* p)
{
	return p == NULL || p->stage == DF_TUTORIAL_STAGE_FINISHED;
}

void df_tutorial_player_cancel(df_tutorial_player* p)
{
	if (p != NULL)
	{
		player_finish(p,
		              df_app_is_closing() ? df_cs("Stopped: Diffractor is closing")
		                                  : df_cs("Stopped: the call was cancelled"),
		              false);
	}
}

static df_tutorial_player* g_active_player = NULL;

bool df_tutorial_start(const df_tutorial_options* options)
{
	/* One playing stops first, so that its finished callback answers its call. */
	df_tutorial_cancel();
	g_active_player = df_tutorial_player_create(df_view_state_instance(), options);
	return g_active_player != NULL;
}

void df_tutorial_cancel(void)
{
	if (g_active_player != NULL)
	{
		df_tutorial_player_cancel(g_active_player);
		df_tutorial_player_destroy(g_active_player);
		g_active_player = NULL;
	}
}

void df_tutorial_tick(void)
{
	if (g_active_player != NULL)
	{
		df_tutorial_player_tick(g_active_player);
		if (df_tutorial_player_is_finished(g_active_player))
		{
			df_tutorial_player_destroy(g_active_player);
			g_active_player = NULL;
		}
	}
}
