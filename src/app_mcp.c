// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What Diffractor tells libdesktop's agent host of itself (app_mcp.h): its name and guidance and help's topics,
// its window - made when a tool first needs it, with the index - what each command needs of the session, what keeps
// the window busy, what status and diagnostics add, what the window offers and the picture types a screenshot is
// saved as beside PNG.

#include "app_mcp.h"

#include "app.h"
#include "app_command_line.h"
#include "app_commands.h"
#include "app_perf.h"
#include "app_record.h"
#include "app_settings.h"
#include "app_text.h"
#include "app_tutorial.h"
#include "app_version.h"
#include "files.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/text/date.h"
#include "model.h"
#include "model_index.h"
#include "model_property.h"
#include "ui_dialog.h"
#include "ui_view.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static const char DF_MCP_INSTRUCTIONS[] =
	"Diffractor organizes the photos, videos and audio on the user's own disks; this session offers its tools. "
	"Start with status: what the session may do, where its window is, and how the index stands. The library "
	"and the window's tools make the window the first time one is called - out of sight unless the session was "
	"started with -mcp-ui:visible - and load the index, which wait_until_idle waits for. Paths are full paths. "
	"Long work answers with a job when it has not finished within wait_s seconds: job_wait waits on, "
	"job_cancel stops it. A dialog that shows or a menu that opens stops input and interrupts the call: "
	"ui_state shows it, dialog_respond answers a dialog and menu_respond chooses from a menu. ui_controls lists "
	"everything the window offers - its buttons, boxes, links and parts, the dialog in front, the open menu's "
	"rows - which ui_act works by id with the input a user gives; coverage says which commands have run and "
	"which controls have been used. The tasks - Sync, Import, Locate, Tags, Rename, Convert, "
	"Metadata, Adjust Date - open with command_run (tool_sync, tool_import and the like); task_set fills in "
	"their panel, their Analyze command plans the work, task_state reads the plan, and their Run command, which "
	"needs -mcp-allow:write, does it. location_suggest finds, for items taken without a place, the item with one "
	"taken nearest in time, which Locate proposes. import_files imports a folder as Import would, without the "
	"window, copying only what no import has taken before. help explains the search language, the .dfv movie and "
	".dft script formats, and what each -mcp-allow tier allows.";

static const char DF_MCP_DFV_HELP[] =
	"A Movie project is a .dfv file: UTF-8 text, one item per line, in the order they play. "
	"# starts a comment line.\n"
	"  t <length> ['<text>']            a screen of text on black for <length> seconds\n"
	"  c <part> <file> ['<caption>'] [!<sound file>]   a clip of the file\n"
	"  s <part> <file> ['<caption>'] [!<sound file>]   the same, marked to be stabilized\n"
	"A part is <from>-<to> in seconds (83.5), minutes and seconds (1:23.5) or hours (1:01:23.5); "
	"either end may be left out, and - alone is the whole file. A photo shows for the part's length: "
	"-6 is six seconds. #<n> after a part plays tune n of a SID file. A file is a full path or one "
	"relative to the project's folder. 'single quotes' read \\n as a new line; \"double quotes\" take "
	"a path as it stands. !sound.wav plays that file in place of the clip's own sound. Check a "
	"project with movie_check, which names each line it cannot read, and make it with movie_render. "
	"docs/movie.md has the whole format.";

static const char DF_MCP_DFT_HELP[] =
	"A tutorial script is a .dft file, one step a line; # starts a comment. Steps before the first say "
	"set the scene; say <id> '<narration>' starts a beat, whose steps run while it is spoken. "
	"ui_input's steps are a script's steps, with no say.\n"
	"  cue <name> | wait <seconds> | settle | hide | list | tooltips on|off\n"
	"  point <anchor> [<seconds>]   the drawn pointer glides there\n"
	"  click [ctrl] [shift] | double-click | right-click   on what the pointer is on\n"
	"  drag <anchor> [<seconds>]    pressed where the pointer is, let go at the anchor\n"
	"  wheel up|down [<notches>]    turned where the pointer is\n"
	"  type '<text>'                into the address box\n"
	"  text '<text>'                into whatever has the keyboard\n"
	"  key <key>                    ctrl+, shift+, alt+ before a letter, digit or enter, escape, space, "
	"tab, backspace, delete, insert, left, right, up, down, home, end, page-up, page-down, plus, minus, "
	"apps, f1 to f12\n"
	"  command <name>               a command, by the name shown in ui_controls or an open menu\n"
	"  open ['<folder or search>'] | select '<file name>' [ctrl]\n"
	"Anchors: address, sidebar, types, map, calendar, month <yyyy>-<mm>, items, preview, view, "
	"button <command>, tile '<file name>' [<x> <y>], at <x> <y>, presentation <x> <y> (on another screen) - x "
	"and y are fractions from the top "
	"left. The pointer and keys are given to the window as its own input, reaching what a user's "
	"would. A script cannot work a dialog or a menu: dialog_respond and menu_respond answer them.";

static const char DF_MCP_TIERS_HELP[] =
	"A session reads by default. The client's configuration starts it with -mcp-allow: to allow more, "
	"comma-separated:\n"
	"  write    change files: movie_render, import_files, ui_input, ui_act, tutorial_run, and commands, dialog "
	"buttons and menu rows that change files\n"
	"  capture  pictures of the screen and of the user's media: screenshot, record_*, tutorial_run\n"
	"  network  work that reaches the network: update checks, crash reports, map tiles\n"
	"  dev      the developer's tools: run_tests, validate_translations, generate_docs, "
	"duplicate_report\n"
	"  launch   opening another program, a folder or a web page on the user's desktop: the help, a "
	"file's folder, a map, Open with. Without it, each is skipped and logged.\n"
	"-mcp-ui:offscreen or visible makes the window at once, out of sight or on the desktop; a "
	"recording needs it visible. -profile:<folder> keeps settings and the index apart from the user's, "
	"and -collection:<folder> makes one folder the whole collection. status says what this session "
	"was started with.";

static const dd_string df_mcp_image_exts[] = {
	DD_STR(".jpg"), DD_STR(".jpeg"), DD_STR(".jpe"), DD_STR(".webp"), DD_STR(".jxl"), DD_STR(".avif"),
};

typedef struct df_mcp_state
{
	bool initialized;
	dd_arena scratch;
	bool scratch_ready;
	char version_buf[64];
	char search_help_buf[4096];
	ui_agent_topic topics[4];
	ui_agent_tool all_tools[UI_AGENT_MAX_TOOLS];
	size_t all_tool_count;
	ui_agent_tool tools[UI_AGENT_MAX_TOOLS];
	size_t tool_count;
	ui_agent_app app_table;
} df_mcp_state;

static df_mcp_state mcp_state;

/* ---- Shared helpers ------------------------------------------------------------------------------------------ */

dd_arena* df_mcp_scratch(void)
{
	if (!mcp_state.scratch_ready)
	{
		dd_arena_init_growable(&mcp_state.scratch, df_alloc(), 0);
		mcp_state.scratch_ready = true;
	}
	return &mcp_state.scratch;
}

bool df_mcp_is_console(void)
{
	return df_command_line_get()->agent.tool.len != 0;
}

double df_mcp_wait_seconds(const ui_agent_call* call)
{
	double wait_s = 50.0;
	if (ui_agent_arg_number(call, df_cs("wait_s"), &wait_s))
	{
		return df_clamp_f64(wait_s, 0.0, 600.0);
	}
	return 50.0;
}

void df_mcp_buf_add_i64(ld_string_buf* b, int64_t value)
{
	char digits[32];
	const int n = snprintf(digits, sizeof digits, "%" PRId64, value);
	if (n > 0)
	{
		ld_string_buf_add(b, dd_string_make((const uint8_t*)digits, (size_t)n));
	}
}

void df_mcp_buf_add_u64(ld_string_buf* b, uint64_t value)
{
	char digits[32];
	const int n = snprintf(digits, sizeof digits, "%" PRIu64, value);
	if (n > 0)
	{
		ld_string_buf_add(b, dd_string_make((const uint8_t*)digits, (size_t)n));
	}
}

void df_mcp_write_date(txt_json_writer* json, dd_string key, int64_t date)
{
	if (!df_date_is_valid(date))
	{
		return;
	}
	uint8_t buf[TXT_DATE_XMP_MAX];
	size_t len = 0;
	const txt_date td = {(uint64_t)date};
	if (txt_date_to_xmp(td, dd_slice_of(buf, sizeof buf), &len) == DD_OK && len > 0)
	{
		txt_json_writer_member_text(json, key, dd_string_make(buf, len));
	}
}

void df_mcp_write_text_if(txt_json_writer* json, dd_string key, dd_string value)
{
	if (value.len != 0)
	{
		txt_json_writer_member_text(json, key, value);
	}
}

static bool snapshot_has_modal(const ui_snapshot* snapshot)
{
	const ui_snapshot_node_list nodes = ui_snapshot_nodes(snapshot);
	for (size_t i = 0; i < nodes.len; ++i)
	{
		if ((nodes.p[i].state & UI_STATE_MODAL) != 0)
		{
			return true;
		}
	}
	return false;
}

bool df_mcp_refused_while_modal(ui_agent_call* call)
{
	static const char refusal[] =
		"A dialog or menu is open, and input waits behind it: ui_state shows it, dialog_respond answers a "
		"dialog and menu_respond a menu";
	if (df_dialog_is_open())
	{
		ui_agent_result_fail(ui_agent_call_result(call), df_cs(refusal));
		return true;
	}
	ui_window* window = df_frame_window();
	if (window == NULL)
	{
		return false;
	}
	dd_pack pack = dd_pack_alloc(df_alloc());
	const ui_snapshot* snapshot = NULL;
	const dd_status status = ui_window_snapshot(window, &pack, &snapshot);
	if (status != DD_OK)
	{
		ui_agent_result_fail(ui_agent_call_result(call), dd_status_name(status));
		return true;
	}
	const bool modal = snapshot_has_modal(snapshot);
	if (pack.allocated && snapshot != NULL)
	{
		dd_block_free(&snapshot->block, df_alloc());
	}
	if (!modal)
	{
		return false;
	}
	ui_agent_result_fail(ui_agent_call_result(call), df_cs(refusal));
	return true;
}

/* ---- View name and command tiers ----------------------------------------------------------------------------- */

dd_string df_mcp_view_name(df_view_type v)
{
	switch (v)
	{
	case DF_VIEW_TYPE_ITEMS: return df_cs("items");
	case DF_VIEW_TYPE_MEDIA: return df_cs("media");
	case DF_VIEW_TYPE_EDIT: return df_cs("edit");
	case DF_VIEW_TYPE_MOVIE: return df_cs("movie");
	case DF_VIEW_TYPE_RENAME: return df_cs("rename");
	case DF_VIEW_TYPE_BATCH: return df_cs("batch");
	case DF_VIEW_TYPE_IMPORT: return df_cs("import");
	case DF_VIEW_TYPE_SYNC: return df_cs("sync");
	case DF_VIEW_TYPE_LOCATE: return df_cs("locate");
	case DF_VIEW_TYPE_TAGS: return df_cs("tags");
	case DF_VIEW_TYPE_EXPLORE: return df_cs("explore");
	case DF_VIEW_TYPE_FACES: return df_cs("faces");
	case DF_VIEW_TYPE_OPTIONS: return df_cs("options");
	case DF_VIEW_TYPE_NONE: break;
	}
	return df_cs("none");
}

typedef struct df_command_rule_entry
{
	df_command id;
	ui_agent_tier need;
	const char* why;
} df_command_rule_entry;

static const char DF_MCP_WHY_CHANGES[] = "changes files, the clipboard or the system";
static const char DF_MCP_WHY_OPENS[] = "opens another program, a folder or a web page on the user's desktop";
static const char DF_MCP_WHY_FACE_BOOK[] = "changes the user's face book";

static const df_command_rule_entry df_mcp_command_rules[] = {
	{DF_CMD_EXIT, UI_AGENT_TIER_REFUSED, "ends the session: close the session's input instead"},
	{DF_CMD_TOOL_SCAN, UI_AGENT_TIER_REFUSED, "works a scanner through the system's own windows"},

	{DF_CMD_BROWSE_OPEN_CONTAININGFOLDER, UI_AGENT_TIER_LAUNCH, DF_MCP_WHY_OPENS},
	{DF_CMD_BROWSE_OPEN_GOOGLEMAP, UI_AGENT_TIER_LAUNCH, DF_MCP_WHY_OPENS},
	{DF_CMD_BROWSE_OPEN_IN_FILE_BROWSER, UI_AGENT_TIER_LAUNCH, DF_MCP_WHY_OPENS},
	{DF_CMD_OPTIONS_HELP, UI_AGENT_TIER_LAUNCH, DF_MCP_WHY_OPENS},
	{DF_CMD_TOOL_OPEN_WITH, UI_AGENT_TIER_LAUNCH, DF_MCP_WHY_OPENS},
	{DF_CMD_VIEW_HELP, UI_AGENT_TIER_LAUNCH, DF_MCP_WHY_OPENS},

	{DF_CMD_EDIT_COPY, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_EDIT_COPY_ITEM_PATH, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_EDIT_CUT, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_EDIT_ITEM_SAVE, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_EDIT_ITEM_SAVE_AND_CLOSE, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_EDIT_ITEM_SAVE_AND_NEXT, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_EDIT_ITEM_SAVE_AND_PREV, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_EDIT_ITEM_SAVE_AS, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_EDIT_PASTE, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_IMPORT_RUN, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_LABEL_APPROVED, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_LABEL_NONE, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_LABEL_REVIEW, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_LABEL_SECOND, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_LABEL_SELECT, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_LABEL_TO_DO, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_LOCATE_RUN, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_LOCATE_UNDO, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_PRINT, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_RATE_1, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_RATE_2, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_RATE_3, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_RATE_4, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_RATE_5, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_RATE_NONE, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_RATE_REJECTED, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_SYNC_RUN, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_TAGS_RUN, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_TAGS_UNDO, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_TOOL_BURN, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_TOOL_COPY_TO_FOLDER, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_TOOL_DELETE, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_TOOL_DESKTOP_BACKGROUND, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_TOOL_EDIT_DESCRIPTION, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_TOOL_EJECT, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_TOOL_FILE_PROPERTIES, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_TOOL_MOVE_TO_FOLDER, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_TOOL_MOVIE_RENDER, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_TOOL_MOVIE_SAVE, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_TOOL_NEW_FOLDER, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_TOOL_ROTATE_ANTICLOCKWISE, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_TOOL_ROTATE_CLOCKWISE, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_TOOL_ROTATE_RESET, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_TOOL_RUN, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_TOOL_SAVE_CURRENT_VIDEO_FRAME, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_TOOL_SHARE, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},

	{DF_CMD_FACE_CONFIRM, UI_AGENT_TIER_WRITE, DF_MCP_WHY_FACE_BOOK},
	{DF_CMD_FACE_HIDE, UI_AGENT_TIER_WRITE, DF_MCP_WHY_FACE_BOOK},
	{DF_CMD_FACE_IMPORT, UI_AGENT_TIER_WRITE, DF_MCP_WHY_FACE_BOOK},
	{DF_CMD_FACE_NAME, UI_AGENT_TIER_WRITE, DF_MCP_WHY_FACE_BOOK},
	{DF_CMD_FACE_NAME_PICTURE, UI_AGENT_TIER_WRITE, DF_MCP_WHY_FACE_BOOK},
	{DF_CMD_FACE_NOT_A_FACE, UI_AGENT_TIER_WRITE, DF_MCP_WHY_FACE_BOOK},
	{DF_CMD_FACE_REJECT, UI_AGENT_TIER_WRITE, DF_MCP_WHY_FACE_BOOK},
	{DF_CMD_FACE_RENAME_PERSON, UI_AGENT_TIER_WRITE, DF_MCP_WHY_FACE_BOOK},
	{DF_CMD_FACE_UNDO_PLACEMENT, UI_AGENT_TIER_WRITE, DF_MCP_WHY_FACE_BOOK},
	{DF_CMD_FACE_SHOW_AGAIN, UI_AGENT_TIER_WRITE, DF_MCP_WHY_FACE_BOOK},
	{DF_CMD_FACE_DELETE, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_FACE_EXPORT, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
	{DF_CMD_FACE_SAVE_NAMES, UI_AGENT_TIER_WRITE, DF_MCP_WHY_CHANGES},
};

ui_agent_tier df_mcp_command_tier(df_command id, dd_string* why)
{
	if (!df_package_updates())
	{
		if (id == DF_CMD_INFO_NEW_VERSION)
		{
			if (why != NULL)
			{
				*why = df_cs("installs another version of Diffractor");
			}
			return UI_AGENT_TIER_REFUSED;
		}
		if (id == DF_CMD_INFO_CHECK_FOR_UPDATES)
		{
			if (why != NULL)
			{
				*why = df_cs("asks diffractor.com for a newer version");
			}
			return UI_AGENT_TIER_NETWORK;
		}
	}

	const size_t n = sizeof df_mcp_command_rules / sizeof df_mcp_command_rules[0];
	for (size_t i = 0; i < n; ++i)
	{
		if (df_mcp_command_rules[i].id == id)
		{
			if (why != NULL)
			{
				*why = df_cs(df_mcp_command_rules[i].why);
			}
			return df_mcp_command_rules[i].need;
		}
	}

	if (why != NULL)
	{
		*why = df_string_empty();
	}
	return UI_AGENT_TIER_READ;
}

/* ---- Busy and caught-up checks ------------------------------------------------------------------------------- */

static bool task_running(void)
{
	const df_view_ops* ops = df_frame_view_ops(df_frame_active_view());
	if (ops == NULL || ops->progress == NULL)
	{
		return false;
	}
	const df_view_progress p = ops->progress(df_view_state_instance());
	return p.shown;
}

static bool task_reviewing(void)
{
	const df_view_ops* ops = df_frame_view_ops(df_frame_active_view());
	if (ops == NULL || ops->reviewing == NULL)
	{
		return false;
	}
	return ops->reviewing(df_view_state_instance());
}

bool df_mcp_window_caught_up(void)
{
	return !task_reviewing();
}

bool df_mcp_busy_reasons(ui_agent_list* list, txt_json_writer* json)
{
	const df_index_state* index = df_app_index();
	const char* reasons[16];
	char task_buf[DF_LINE_CAP];
	size_t count = 0;

	if (!df_index_state_is_init_complete(index))
	{
		reasons[count++] = "loading the index";
	}
	if (sys_atomic_load_u32(&index->scanning_items) != 0)
	{
		reasons[count++] = "scanning";
	}
	if (sys_atomic_load_u32(&index->searching) != 0)
	{
		reasons[count++] = "searching";
	}
	if (sys_atomic_load_u32(&index->indexing) != 0)
	{
		reasons[count++] = "indexing";
	}
	if (sys_atomic_load_u32(&index->thumbnailing_items) != 0)
	{
		reasons[count++] = "making thumbnails";
	}
	if (df_loading_media_read() != 0)
	{
		reasons[count++] = "loading media";
	}
	if (df_tutorial_is_running())
	{
		reasons[count++] = "acting out steps";
	}
	if (task_running())
	{
		const df_view_ops* ops = df_frame_view_ops(df_frame_active_view());
		const dd_string op_name = (ops != NULL && ops->operation_name != NULL)
		                              ? ops->operation_name(df_view_state_instance())
		                              : df_string_empty();
		if (op_name.len == 0)
		{
			reasons[count++] = "running the task";
		}
		else
		{
			snprintf(task_buf, sizeof task_buf, "running %.*s", (int)op_name.len, (const char*)op_name.p);
			reasons[count++] = task_buf;
		}
	}
	if (task_reviewing())
	{
		reasons[count++] = "working out the review";
	}

	for (size_t i = 0; i < count; ++i)
	{
		const dd_string s = df_cs(reasons[i]);
		if (list != NULL)
		{
			ui_agent_list_add(list, s);
		}
		if (json != NULL)
		{
			txt_json_writer_text(json, s);
		}
	}
	return count != 0;
}

/* ---- ui_agent_app hooks -------------------------------------------------------------------------------------- */

static dd_status mcp_make_window(void* ctx, dd_error* error)
{
	(void)ctx;
	if (df_frame_is_open())
	{
		return DD_OK;
	}
	return df_frame_start_window(true, error);
}

static void mcp_update(void* ctx)
{
	(void)ctx;
	if (df_frame_is_open())
	{
		df_commands_update_state();
	}
}

static void mcp_busy(void* ctx, ui_agent_list* out)
{
	(void)ctx;
	if (df_frame_is_open())
	{
		(void)df_mcp_busy_reasons(out, NULL);
	}
}

static bool mcp_caught_up(void* ctx)
{
	(void)ctx;
	return df_mcp_window_caught_up();
}

static void mcp_status(void* ctx, ui_agent_out* out)
{
	(void)ctx;
	const df_index_state* index = df_app_index();
	const bool started = df_frame_is_open();
	const df_command_line* cl = df_command_line_get();
	txt_json_writer* json = out->json;

	txt_json_writer_member_text(json, df_cs("profile"),
	                            cl->profile_folder[0] != '\0' ? df_cs(cl->profile_folder) : df_cs("the user's own"));

	uint8_t cache_buf[DF_PATH_CAP];
	dd_string cache_folder = df_string_empty();
	if (df_app_cache_folder(dd_slice_of(cache_buf, sizeof cache_buf), &cache_folder) == DD_OK)
	{
		txt_json_writer_member_text(json, df_cs("cache_folder"), cache_folder);
	}
	else
	{
		txt_json_writer_member_text(json, df_cs("cache_folder"), df_string_empty());
	}

	txt_json_writer_key(json, df_cs("collection"));
	txt_json_writer_array(json);
	df_index_roots roots = df_index_folders(&df_setting()->collection);
	for (size_t i = 0; i < roots.folders.count; ++i)
	{
		const dd_string* folder = (const dd_string*)df_array_at(&roots.folders, i);
		txt_json_writer_text(json, *folder);
	}
	df_index_roots_free(&roots);
	txt_json_writer_end_array(json);
	txt_json_writer_member_boolean(json, df_cs("settings_saved"), false);

	ui_agent_options agent_opts;
	ui_agent_command_line_options(&cl->agent, &agent_opts);
	dd_string presence_str = df_cs("none");
	if (agent_opts.presence == UI_AGENT_PRESENCE_OFFSCREEN)
	{
		presence_str = df_cs("offscreen");
	}
	else if (agent_opts.presence == UI_AGENT_PRESENCE_VISIBLE)
	{
		presence_str = df_cs("visible");
	}
	txt_json_writer_key(json, df_cs("window"));
	txt_json_writer_object(json);
	txt_json_writer_member_text(json, df_cs("presence"), presence_str);
	txt_json_writer_member_boolean(json, df_cs("made"), started);
	txt_json_writer_end_object(json);

	txt_json_writer_key(json, df_cs("withheld"));
	txt_json_writer_array(json);
	for (size_t i = 0; i < mcp_state.all_tool_count; ++i)
	{
		const ui_agent_tool* t = &mcp_state.all_tools[i];
		if (!ui_agent_allows(&agent_opts.allow, t->tier))
		{
			txt_json_writer_object(json);
			txt_json_writer_member_text(json, df_cs("tool"), t->name);
			txt_json_writer_member_text(json, df_cs("need"), ui_agent_tier_name(t->tier));
			txt_json_writer_end_object(json);
		}
	}
	txt_json_writer_end_array(json);

	const bool ready = started && df_index_state_is_init_complete(index);
	txt_json_writer_key(json, df_cs("index"));
	txt_json_writer_object(json);
	txt_json_writer_member_boolean(json, df_cs("started"), started);
	txt_json_writer_member_boolean(json, df_cs("ready"), ready);
	txt_json_writer_member_integer(json, df_cs("items"), (int64_t)index->stats.index_item_count);
	txt_json_writer_member_integer(json, df_cs("folders"), (int64_t)index->stats.index_folder_count);
	txt_json_writer_key(json, df_cs("busy"));
	txt_json_writer_array(json);
	if (started)
	{
		(void)df_mcp_busy_reasons(NULL, json);
	}
	txt_json_writer_end_array(json);
	txt_json_writer_end_object(json);

	if (!started)
	{
		ld_string_buf_add(out->text, df_cs("index not loaded until a tool needs it"));
	}
	else if (ready)
	{
		ld_string_buf_add(out->text, df_cs("index ready, "));
		df_mcp_buf_add_i64(out->text, (int64_t)index->stats.index_item_count);
		ld_string_buf_add(out->text, df_cs(" items"));
	}
	else
	{
		ld_string_buf_add(out->text, df_cs("index loading"));
	}
}

static void mcp_view(void* ctx, ui_agent_out* out, size_t listed)
{
	(void)ctx;
	df_mcp_write_view(out, listed);
	txt_json_writer_member_boolean(out->json, df_cs("acting"), df_tutorial_is_running());
	df_screen_recording* rec = df_frame_recording();
	if (rec != NULL && !df_screen_recording_is_finished(rec))
	{
		txt_json_writer_key(out->json, df_cs("recording"));
		txt_json_writer_object(out->json);
		txt_json_writer_member_number(out->json, df_cs("seconds"), df_screen_recording_elapsed(rec));
		txt_json_writer_end_object(out->json);
	}
}

static void mcp_facts(void* ctx, ui_agent_list* names_and_values)
{
	(void)ctx;
	df_array pairs;
	df_array_init(&pairs, sizeof(df_app_info_pair));
	if (df_frame_calc_app_info(df_app_index(), true, &pairs) == DD_OK)
	{
		for (size_t i = 0; i < pairs.count; ++i)
		{
			const df_app_info_pair* p = (const df_app_info_pair*)df_array_at(&pairs, i);
			ui_agent_list_add(names_and_values, p->key);
			ui_agent_list_add(names_and_values, df_text_of(dd_view_of((const uint8_t*)p->value, sizeof p->value)));
		}
	}
	df_array_free(&pairs);
}

static void mcp_counters(void* ctx, ui_agent_out* out)
{
	(void)ctx;
	const df_query_counters* q = df_query_perf();
	const df_file_counters* f = df_file_perf();
	const df_db_counters* d = df_db_perf();
	const df_thumbnail_counters* th = df_thumbnail_perf();
	txt_json_writer* json = out->json;

	txt_json_writer_member_integer(json, df_cs("queries"), (int64_t)q->queries);
	txt_json_writer_member_integer(json, df_cs("query_ms"), (int64_t)(q->query_us / 1000));
	txt_json_writer_member_integer(json, df_cs("query_max_ms"), (int64_t)(q->query_max_us / 1000));
	txt_json_writer_member_integer(json, df_cs("file_scans"), (int64_t)f->scans);
	txt_json_writer_member_integer(json, df_cs("file_loads"), (int64_t)f->loads);
	txt_json_writer_member_integer(json, df_cs("file_load_max_ms"), (int64_t)(f->load_max_us / 1000));
	txt_json_writer_member_integer(json, df_cs("decodes"), (int64_t)f->decodes);
	txt_json_writer_member_integer(json, df_cs("metadata_errors"), (int64_t)f->metadata_errors);
	txt_json_writer_member_integer(json, df_cs("db_items_written"), (int64_t)d->items_written);
	txt_json_writer_member_integer(json, df_cs("db_thumbs_written"), (int64_t)d->thumbs_written);
	txt_json_writer_member_integer(json, df_cs("thumbnail_plans"), (int64_t)th->plans);
	txt_json_writer_member_integer(json, df_cs("thumbnail_load_failures"), (int64_t)th->load_failures);
}

static dd_status mcp_encode(void* ctx, const dd_image_view* image, dd_string extension, dd_arena* arena,
                            dd_view_u8* out)
{
	(void)ctx;
	const df_image_format fmt = df_extension_to_format(extension);
	if (fmt == DF_IMAGE_FORMAT_UNKNOWN)
	{
		return DD_UNSUPPORTED;
	}
	df_image* surface = df_image_copy(*image);
	if (surface == NULL)
	{
		return DD_NO_MEMORY;
	}
	df_files ff;
	const dd_status init_status = df_files_init(&ff);
	if (init_status != DD_OK)
	{
		df_image_release(surface);
		return init_status;
	}
	const df_file_encode_params params = df_file_encode_params_default();
	lf_embedded_metadata meta = {0};
	const df_encoded_image* encoded = df_files_surface_to_image(&ff, surface, &meta, &params, fmt, NULL);
	df_files_free(&ff);
	df_image_release(surface);

	if (encoded == NULL)
	{
		return DD_UNSUPPORTED;
	}
	const dd_view_u8 bytes = df_encoded_image_data(encoded);
	uint8_t* copy = dd_arena_alloc_uninit(arena, bytes.len, 1);
	if (copy == NULL)
	{
		df_encoded_image_release(encoded);
		return DD_NO_MEMORY;
	}
	if (bytes.len != 0)
	{
		memcpy(copy, bytes.p, bytes.len);
	}
	*out = dd_view_of(copy, bytes.len);
	df_encoded_image_release(encoded);
	return DD_OK;
}

/* ---- Initialization of static tables ------------------------------------------------------------------------- */

static void build_search_help(void)
{
	df_prop_scope scopes[DF_PROP_KEY_COUNT + 1];
	const size_t scope_count = df_search_scopes((df_prop_scope_slice){scopes, DF_PROP_KEY_COUNT + 1});

	ld_string_buf sb = ld_string_buf_make(
		dd_slice_of((uint8_t*)mcp_state.search_help_buf, sizeof mcp_state.search_help_buf));
	ld_string_buf_add(
		&sb,
		df_cs("The search language is the address box's. Words, and \"quoted phrases\", match names and metadata; "
	          "scope:value narrows a word to one property, as tag:holiday or camera:canon; @photo, @video, @audio "
	          "and @commodore ask for a kind of file; @raw, @hdr, @animated, @transparent, @panorama, @wide, "
	          "@portrait, @landscape, @square and @slowmo for how a picture or video was made; and @duplicates for "
	          "the files the collection holds more than one copy "
	          "of; a number or a date after < or > compares, as rating:>3 or created:>2019, and a date alone, as "
	          "2019-07-13, asks for that day; original:christmas, original:\"christmas eve\", original:\"new year\" "
	          "and original:easter (or original:\"orthodox easter\") ask for the items taken then in any year; ! or - "
	          "before a term leaves out what it matches; * in a word stands for any run of characters, the word found "
	          "wherever it would be without one; and, or and parentheses combine terms; with:<property> and "
	          "without:<property> ask whether an item has one, as without:location. A full folder path searches that "
	          "folder, and ending it with ** searches its subfolders too; - before a folder path leaves that folder "
	          "out instead, with ** everything under it. search runs a query without changing the window, in order "
	          "of path, of when each item was taken, or of its set of copies; navigate shows it there.\n\nScopes: "));

	bool first = true;
	for (size_t i = 0; i < scope_count; ++i)
	{
		if (dd_string_eq(scopes[i].scope, df_cs("any")))
		{
			continue;
		}
		if (!first)
		{
			ld_string_buf_add(&sb, df_cs(", "));
		}
		ld_string_buf_add(&sb, scopes[i].scope);
		first = false;
	}
}

static void append_tools(const ui_agent_tool* src, size_t count, const ui_agent_allow* allow)
{
	for (size_t i = 0; i < count; ++i)
	{
		if (mcp_state.all_tool_count < UI_AGENT_MAX_TOOLS)
		{
			mcp_state.all_tools[mcp_state.all_tool_count++] = src[i];
		}
		if (ui_agent_allows(allow, src[i].tier) && mcp_state.tool_count < UI_AGENT_MAX_TOOLS)
		{
			mcp_state.tools[mcp_state.tool_count++] = src[i];
		}
	}
}

static void ensure_initialized(void)
{
	if (mcp_state.initialized)
	{
		return;
	}
	mcp_state.initialized = true;

	const dd_string ver = df_format_version(true,
	                                        dd_slice_of((uint8_t*)mcp_state.version_buf, sizeof mcp_state.version_buf));
	build_search_help();

	mcp_state.topics[0] = (ui_agent_topic){.name = DD_STR("search"), .text = df_cs(mcp_state.search_help_buf)};
	mcp_state.topics[1] = (ui_agent_topic){.name = DD_STR("dfv"), .text = df_cs(DF_MCP_DFV_HELP)};
	mcp_state.topics[2] = (ui_agent_topic){.name = DD_STR("dft"), .text = df_cs(DF_MCP_DFT_HELP)};
	mcp_state.topics[3] = (ui_agent_topic){.name = DD_STR("tiers"), .text = df_cs(DF_MCP_TIERS_HELP)};

	ui_agent_options agent_opts;
	memset(&agent_opts, 0, sizeof agent_opts);
	dd_arena* scratch = df_mcp_scratch();
	const dd_arena_mark mark = dd_arena_save(scratch);
	dd_view_string sys_args = {NULL, 0};
	if (sys_command_line(scratch, &sys_args) == DD_OK && sys_args.len > 1)
	{
		ui_agent_command_line agent_line;
		ui_agent_command_line_parse(dd_view_string_make(sys_args.p + 1, sys_args.len - 1), &agent_line);
		ui_agent_command_line_options(&agent_line, &agent_opts);
	}
	else
	{
		ui_agent_command_line_options(&df_command_line_get()->agent, &agent_opts);
	}
	dd_arena_restore(scratch, mark);

	mcp_state.all_tool_count = 0;
	mcp_state.tool_count = 0;
	size_t n = 0;
	const ui_agent_tool* t = df_mcp_engine_tools(&n);
	append_tools(t, n, &agent_opts.allow);
	t = df_mcp_library_tools(&n);
	append_tools(t, n, &agent_opts.allow);
	t = df_mcp_ui_tools(&n);
	append_tools(t, n, &agent_opts.allow);
	t = df_mcp_face_tools(&n);
	append_tools(t, n, &agent_opts.allow);

	mcp_state.app_table = (ui_agent_app){
		.name = DD_STR("Diffractor"),
		.version = ver,
		.instructions = df_cs(DF_MCP_INSTRUCTIONS),
		.topics = mcp_state.topics,
		.topic_count = sizeof mcp_state.topics / sizeof mcp_state.topics[0],
		.tools = mcp_state.tools,
		.tool_count = mcp_state.tool_count,
		.make_window = mcp_make_window,
		.update = mcp_update,
		.busy = mcp_busy,
		.caught_up = mcp_caught_up,
		.status = mcp_status,
		.view = mcp_view,
		.facts = mcp_facts,
		.counters = mcp_counters,
		.image_types = df_mcp_image_exts,
		.image_type_count = sizeof df_mcp_image_exts / sizeof df_mcp_image_exts[0],
		.encode = mcp_encode,
	};
}

const ui_agent_app* df_mcp_app(void)
{
	ensure_initialized();
	return &mcp_state.app_table;
}

const ui_agent_tool* df_mcp_tools(size_t* count)
{
	ensure_initialized();
	if (count != NULL)
	{
		*count = mcp_state.tool_count;
	}
	return mcp_state.tools;
}
