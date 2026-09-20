// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Command line argument parsing.

#include "app_command_line.h"

#include "libdesktop/sys/file.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/text/strings.h"

static df_command_line g_command_line = {.test_filter = "*"};

df_command_line* df_command_line_get(void)
{
	return &g_command_line;
}

void df_command_line_reset(df_command_line* cl)
{
	LD_CHECK(cl != NULL);
	memset(cl, 0, sizeof *cl);
	(void)df_text_copy(dd_slice_of(cl->test_filter, sizeof cl->test_filter), df_cs("*"));
}

static bool is_switch_eq(dd_string op, dd_string name)
{
	return df_text_ieq(op, name);
}

static bool switch_value(dd_string op, dd_string prefix, dd_string* value)
{
	if (op.len > prefix.len)
	{
		const dd_string head = {op.p, prefix.len};
		if (df_text_ieq(head, prefix))
		{
			value->p = op.p + prefix.len;
			value->len = op.len - prefix.len;
			return true;
		}
	}
	return false;
}

static bool is_windows_semantics(void)
{
	return sys_environment_facts_now().family == SYS_FAMILY_WINDOWS;
}

static bool is_path_like(dd_string s)
{
	if (s.len == 0)
	{
		return false;
	}
	if (is_windows_semantics() && s.len >= 2 && s.p[1] == ':')
	{
		return true;
	}
	for (size_t i = 0; i < s.len; i++)
	{
		if (s.p[i] == '/' || s.p[i] == '\\')
		{
			return true;
		}
	}
	return false;
}

static dd_status parse_command_line_parts(df_command_line* cl, dd_view_string parts)
{
	const bool win = is_windows_semantics();

	for (size_t i = 0; i < parts.len; i++)
	{
		const dd_string part = parts.p[i];
		if (part.len == 0)
		{
			continue;
		}

		if (ui_agent_command_line_read(&cl->agent, part))
		{
			continue;
		}

		const bool starts_switch = part.p[0] == '-' || (win && part.p[0] == '/');
		if (starts_switch && part.len > 1u)
		{
			const size_t skip = part.p[1] == '-' ? 2u : 1u;
			const dd_string op = {part.p + skip, part.len - skip};
			dd_string value = df_string_empty();

			if (is_switch_eq(op, df_cs("no-gpu")))
			{
				cl->no_gpu = true;
			}
			else if (is_switch_eq(op, df_cs("no-indexing")))
			{
				cl->no_indexing = true;
			}
			else if (is_switch_eq(op, df_cs("new-window")))
			{
				cl->new_window = true;
			}
			else if (is_switch_eq(op, df_cs("test")))
			{
				cl->console_test = true;
			}
			else if (switch_value(op, df_cs("test:"), &value))
			{
				cl->console_test = true;
				(void)df_text_copy(dd_slice_of(cl->test_filter, sizeof cl->test_filter), value);
			}
			else if (switch_value(op, df_cs("test-temp:"), &value))
			{
				(void)df_path_copy(dd_slice_of(cl->test_temp_folder, sizeof cl->test_temp_folder), value);
			}
			else if (is_switch_eq(op, df_cs("validate-po")))
			{
				cl->validate_po = true;
			}
			else if (switch_value(op, df_cs("profile:"), &value))
			{
				if (df_path_copy(dd_slice_of(cl->profile_folder, sizeof cl->profile_folder), value).len == 0)
				{
					return DD_TOO_LARGE;
				}
			}
			else if (switch_value(op, df_cs("collection:"), &value))
			{
				if (df_path_copy(dd_slice_of(cl->collection_folder, sizeof cl->collection_folder), value).len == 0)
				{
					return DD_TOO_LARGE;
				}
			}
		}
		else if (txt_str_ends(part, df_cs("**")))
		{
			char text_buf[DF_PATH_CAP];
			dd_string text = df_string_empty();
			if (win && part.len == 4u && part.p[1] == ':')
			{
				text_buf[0] = (char)part.p[0];
				text_buf[1] = ':';
				text_buf[2] = '\\';
				text_buf[3] = '*';
				text_buf[4] = '*';
				text_buf[5] = 0;
				text = df_text_of(dd_view_of(text_buf, 6u));
			}
			else
			{
				text = df_text_copy(dd_slice_of(text_buf, sizeof text_buf), part);
			}

			if (is_path_like(text) && text.len >= 2u)
			{
				dd_string folder = {text.p, text.len - 2u};
				if (folder.len > 1u && (folder.p[folder.len - 1u] == '/' || folder.p[folder.len - 1u] == '\\'))
				{
					if (!(win && folder.len == 3u && folder.p[1] == ':'))
					{
						folder.len -= 1u;
					}
				}
				if (df_path_is_folder(folder))
				{
					(void)df_path_copy(dd_slice_of(cl->folder_path, sizeof cl->folder_path), folder);
					cl->folder_recursive = true;
					cl->selection[0] = 0;
				}
			}
		}
		else if (is_path_like(part))
		{
			if (df_path_is_folder(part))
			{
				(void)df_path_copy(dd_slice_of(cl->folder_path, sizeof cl->folder_path), part);
				cl->folder_recursive = false;
				cl->selection[0] = 0;
			}
			else if (df_path_is_file(part))
			{
				const dd_string parent = sys_path_folder(part);
				(void)df_path_copy(dd_slice_of(cl->folder_path, sizeof cl->folder_path), parent);
				cl->folder_recursive = false;
				(void)df_text_copy(dd_slice_of(cl->selection, sizeof cl->selection), part);
			}
		}
	}
	return DD_OK;
}

dd_status df_command_line_parse(df_command_line* cl, dd_string command_line_text)
{
	LD_CHECK(cl != NULL);
	df_command_line_reset(cl);

	const dd_string trimmed = txt_str_trim(command_line_text);
	if (trimmed.len >= sizeof cl->raw_text)
	{
		return DD_TOO_LARGE;
	}
	const dd_string saved = df_text_copy(dd_slice_of(cl->raw_text, sizeof cl->raw_text), trimmed);
	dd_string stack[128];
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 0);
	dd_view_string parts;
	dd_status st = df_text_split_grow(saved, true, txt_str_is_white_space, (dd_slice_string){stack, 128}, &scratch,
	                                  &parts);
	if (st == DD_OK)
	{
		st = parse_command_line_parts(cl, parts);
	}
	dd_arena_free(&scratch);
	if (st != DD_OK)
	{
		df_command_line_reset(cl);
	}
	return st;
}

dd_status df_command_line_parse_args(df_command_line* cl, dd_view_string args)
{
	LD_CHECK(cl != NULL);
	df_command_line_reset(cl);
	if (args.len <= 1)
	{
		return DD_OK;
	}

	dd_string stack[128];
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 0);
	const size_t count = args.len - 1;
	dd_string* parts = stack;
	if (count > sizeof stack / sizeof stack[0])
	{
		size_t bytes = 0;
		parts = dd_mul_size(count, sizeof(dd_string), &bytes)
		            ? (dd_string*)dd_arena_alloc(&scratch, bytes, _Alignof(dd_string))
		            : NULL;
	}

	dd_status st = parts != NULL ? DD_OK : DD_NO_MEMORY;
	size_t used = 0;
	size_t kept = 0;
	for (size_t i = 1; st == DD_OK && i < args.len; ++i)
	{
		const dd_string a = args.p[i];
		if (a.len == 0)
		{
			continue;
		}
		/* Each argument is kept whole, with its zero byte, in raw_text, which the agent's views point into. */
		if (a.len >= sizeof cl->raw_text - used)
		{
			st = DD_TOO_LARGE;
			break;
		}
		memcpy(cl->raw_text + used, a.p, a.len);
		cl->raw_text[used + a.len] = '\0';
		parts[kept++] = dd_string_make((const uint8_t*)cl->raw_text + used, a.len);
		used += a.len + 1;
	}
	if (st == DD_OK)
	{
		st = parse_command_line_parts(cl, (dd_view_string){parts, kept});
	}
	dd_arena_free(&scratch);
	if (st != DD_OK)
	{
		df_command_line_reset(cl);
	}
	return st;
}

dd_string df_command_line_format_restart(const df_command_line* cl, dd_slice_u8 out)
{
	LD_CHECK(cl != NULL);
	dd_string result = df_text_copy(out, df_string_empty());
	if (cl->no_gpu)
	{
		result = df_text_append(out, df_cs(" -no-gpu"));
	}
	if (cl->no_indexing)
	{
		result = df_text_append(out, df_cs(" -no-indexing"));
	}
	if (cl->new_window)
	{
		result = df_text_append(out, df_cs(" -new-window"));
	}
	return result;
}

bool df_command_line_can_forward_file(const df_command_line* cl)
{
	LD_CHECK(cl != NULL);
	return !cl->new_window && cl->selection[0] != 0 && !cl->no_gpu && !cl->no_indexing && !cl->console_test &&
	       !cl->validate_po && !ui_agent_command_line_wanted(&cl->agent) && cl->profile_folder[0] == 0 &&
	       cl->collection_folder[0] == 0;
}
