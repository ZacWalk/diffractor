// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Command line argument parsing: the folder or file to open, the startup options a user or Windows' restart
// passes, the test suite's switches, an agent session (-mcp) and its options, a single tool call (-tool:), and the
// profile and collection a run keeps apart from the user's.

#ifndef DF_APP_COMMAND_LINE_H
#define DF_APP_COMMAND_LINE_H

#include "df_base.h"
#include "libdesktop/ui/agent.h"

typedef struct df_command_line
{
	char selection[DF_PATH_CAP];
	char folder_path[DF_PATH_CAP];
	bool folder_recursive;

	bool no_gpu;
	bool no_indexing;
	bool new_window;
	bool console_test;
	char test_filter[256];
	char test_temp_folder[DF_PATH_CAP];
	bool validate_po;

	ui_agent_command_line agent;

	char profile_folder[DF_PATH_CAP];
	char collection_folder[DF_PATH_CAP];

	/* Backing storage for agent's dd_string views so they stay valid as long as this struct does. */
	char raw_text[DF_MESSAGE_CAP];
} df_command_line;

/* Process-wide parsed command line. UI thread during startup, read-only afterwards. */
df_command_line* df_command_line_get(void);

/* Resets cl to defaults ("*" test_filter, all flags false, empty paths). */
void df_command_line_reset(df_command_line* cl);

/* Parses command_line_text into cl, splitting it at white space outside double quotes. */
dd_status df_command_line_parse(df_command_line* cl, dd_string command_line_text);

/* Parses the process's arguments, program first, into cl: each is one part as given, whatever quotes or white space it
   holds. DD_TOO_LARGE when together they do not fit raw_text. */
dd_status df_command_line_parse_args(df_command_line* cl, dd_view_string args);

/* Formats the restart flags (" -no-gpu -no-indexing -new-window") into out and returns a view. */
dd_string df_command_line_format_restart(const df_command_line* cl, dd_slice_u8 out);

/* Whether this command line is a plain file open that can be forwarded to an existing window. */
bool df_command_line_can_forward_file(const df_command_line* cl);

#endif
