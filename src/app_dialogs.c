// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The dialogs commands open that are features in their own right - the update offer, the
// keyboard reference, About, index maintenance, sharing, Open With and Copy or Move to Folder.

#include "app_dialogs.h"

#include "app.h"
#include "app_commands.h"
#include "app_match.h"
#include "app_search.h"
#include "app_settings.h"
#include "app_sidebar.h"
#include "app_text.h"
#include "app_util.h"
#include "app_version.h"
#include "df_async.h"
#include "files.h"
#include "libdesktop/draw/list.h"
#include "libdesktop/draw/text.h"
#include "libdesktop/draw/textures.h"
#include "libdesktop/platform/app.h"
#include "libdesktop/platform/clipboard.h"
#include "libdesktop/platform/data.h"
#include "libdesktop/platform/dialogs.h"
#include "libdesktop/platform/system.h"
#include "libdesktop/sys/app.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/known.h"
#include "libdesktop/sys/launch.h"
#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/transfer.h"
#include "libdesktop/sys/volume.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/json.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/text/wildcard.h"
#include "libdesktop/ui/bind.h"
#include "libdesktop/ui/command.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/def.h"
#include "libdesktop/ui/event.h"
#include "libdesktop/ui/theme.h"
#include "libdesktop/ui/window.h"
#include "libdesktop/web/client.h"
#include "libdesktop/web/download.h"
#include "model.h"
#include "model_db.h"
#include "model_index.h"
#include "model_search.h"
#include "platform_media_shell.h"
#include "ui_dialog.h"
#include "ui_elements.h"
#include "ui_view.h"
#include "util_zip.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static const dd_string DF_DOCS_URL = DD_STR("https://www.diffractor.com/docs");
static const dd_string DF_RELEASES_URL = DD_STR("https://www.diffractor.com/releases");
static const dd_string DF_SUPPORT_URL = DD_STR("https://github.com/ZacWalk/diffractor/issues");
static const dd_string DF_DONATE_URL = DD_STR("https://www.paypal.com/donate/?hosted_button_id=HX5NRS9JGKLRL");
static const dd_string DF_BLOG_URL = DD_STR("https://www.diffractor.com/blog");

/* ---- Update dialog ------------------------------------------------------------------------------------------- */

dd_string df_update_installer_name(sys_machine_arch machine)
{
	return machine == SYS_ARCH_X86 ? df_cs("diffractor-setup-x86.exe") : df_cs("diffractor-setup.exe");
}

/* The stop of the update check or download the dialog waits for, and of the diagnostics report being sent; NULL when
   there is none. Each is in its job's own block, which only the UI thread frees, so cancelling one job and starting
   the next never touches the wrong one. A job whose stop is no longer here is stale. */
static sys_cancel* update_stop;
static sys_cancel* send_info_stop;

static void stop_web_job(sys_cancel** stop)
{
	if (*stop != NULL)
	{
		sys_cancel_request(*stop);
		*stop = NULL;
	}
}

void df_dialogs_stop_web(void)
{
	stop_web_job(&update_stop);
	stop_web_job(&send_info_stop);
}

typedef struct df_update_check_result
{
	df_ui_parcel parcel;
	sys_cancel stop;
	char version[DF_SHORT_TEXT_CAP];
} df_update_check_result;

typedef struct df_update_dl_result
{
	df_ui_parcel parcel;
	sys_cancel stop;
	bool ok;
	char path[DF_PATH_CAP];
} df_update_dl_result;

static void update_check_release(void* block)
{
	dd_free(df_alloc(), block, sizeof(df_update_check_result));
}

static void on_update_cancel(void* ctx, uint32_t button)
{
	(void)ctx;
	(void)button;
	stop_web_job(&update_stop);
}

static void update_dl_result_release(void* block)
{
	df_update_dl_result* res = (df_update_dl_result*)block;
	dd_free(df_alloc(), res, sizeof *res);
}

static void install_downloaded_update(dd_view_u8 path)
{
	uint8_t folder_buf[DF_PATH_CAP];
	dd_string module_folder = df_cs("");
	dd_error err = {0};
	dd_status st = sys_app_running_folder(dd_slice_of(folder_buf, sizeof folder_buf), &module_folder, &err);
	if (st == DD_OK && module_folder.len != 0)
	{
		st = df_platform_install(df_text_of(path), module_folder, df_cs("Zachariah Walker"), &err);
	}
	if (st != DD_OK || module_folder.len == 0)
	{
		char msg_buf[DF_MESSAGE_TEXT_CAP];
		snprintf(msg_buf, sizeof msg_buf, "%.*s%s%s", (int)df_tt(DF_T_UPDATE_FAILED).len,
		         (const char*)df_tt(DF_T_UPDATE_FAILED).p, err.text[0] != 0 ? ": " : "", err.text);
		(void)df_dialog_message(DF_ICON_ERROR, df_cs("Diffractor"), df_cs(msg_buf), NULL, NULL);
	}
}

static void update_download_done_ui(df_ui_parcel* parcel)
{
	df_update_dl_result* res = (df_update_dl_result*)parcel;

	const bool stale = update_stop != &res->stop;
	const bool ok = res->ok;
	/* res keeps the path until it is released, so the install reads it where it lies rather than from a copy. */
	const dd_string path = df_text_of(dd_view_of(res->path, sizeof res->path));

	if (stale)
	{
		update_dl_result_release(res);
		return;
	}

	update_stop = NULL;
	df_dialog_status_close();

	if (!ok || path.len == 0)
	{
		update_dl_result_release(res);
		(void)df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_UPDATE_TITLE), df_tt(DF_T_UPDATE_FAILED), NULL, NULL);
		return;
	}

	install_downloaded_update(dd_view_of(res->path, sizeof res->path));
	update_dl_result_release(res);
}

static void update_download_worker(void* block)
{
	df_update_dl_result* res = block;
	if (!sys_cancel_requested(&res->stop) && df_network_allowed())
	{
		const sys_environment_facts facts = sys_environment_facts_now();
		const dd_string installer = df_update_installer_name((sys_machine_arch)facts.machine);
		const sys_app app_info = {.name = df_cs("Diffractor"), .stem = df_cs("diffractor")};
		const web_download dl = {
			.host = {.name = df_cs("diffractor.com")},
			.file_name = installer,
			.expected_signer = df_cs("Zachariah Walker"),
			.app = &app_info,
			.cancel = &res->stop,
		};

		uint8_t arena_buf[4096];
		dd_arena scratch;
		dd_arena_init_growable_over(&scratch, dd_slice_of(arena_buf, sizeof arena_buf), df_alloc(), 4096);
		dd_string out_path = df_cs("");
		const dd_status st = web_download_and_verify(&dl, &scratch, dd_slice_of(res->path, sizeof res->path), &out_path,
		                                             NULL);
		dd_arena_free(&scratch);
		res->ok = (st == DD_OK && out_path.len > 0);
	}

	df_ui_post_parcel(&res->parcel, update_download_done_ui);
}

static void on_update_offer_button(void* ctx, uint32_t button)
{
	(void)ctx;
	if (button == DF_DIALOG_CUSTOM1)
	{
		df_update_dl_result* res = dd_alloc(df_alloc(), sizeof *res);
		if (res == NULL || df_dialog_status_show(DF_ICON_IMPORT, df_tt(DF_T_UPDATE_PLEASE_WAIT), true, on_update_cancel,
		                                         NULL) != DD_OK)
		{
			if (res != NULL) update_dl_result_release(res);
			(void)df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_UPDATE_TITLE), df_tt(DF_T_UPDATE_FAILED), NULL, NULL);
			return;
		}
		memset(res, 0, sizeof *res);
		update_stop = &res->stop;
		if (df_async_post_owned(DF_QUEUE_WEB, update_download_worker, res, update_dl_result_release) != DD_OK)
		{
			update_stop = NULL;
			df_dialog_status_close();
			(void)df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_UPDATE_TITLE), df_tt(DF_T_UPDATE_FAILED), NULL, NULL);
		}
	}
	else if (button == DF_DIALOG_CUSTOM2)
	{
		const int64_t days = sys_utc_now() / (INT64_C(86400) * INT64_C(10000000));
		df_setting()->min_show_update_day = (int32_t)(days + 7);
		df_frame_save_options(false);
		df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_APP_LAYOUT);
	}
	else if (button == DF_DIALOG_CUSTOM3)
	{
		(void)sys_open_url(DF_BLOG_URL, NULL);
	}
}

static void update_check_done_ui(df_ui_parcel* parcel)
{
	const df_update_check_result res = *(df_update_check_result*)parcel;
	const bool stale = update_stop != &((df_update_check_result*)parcel)->stop;
	update_check_release(parcel);

	if (stale)
	{
		return;
	}

	update_stop = NULL;
	df_dialog_status_close();

	const dd_string title = df_tt(DF_T_UPDATE_TITLE);
	if (res.version[0] == 0)
	{
		(void)df_dialog_message(DF_ICON_ERROR, title, df_tt(DF_T_UPDATE_CHECK_FAILED), NULL, NULL);
		return;
	}

	const dd_string found = df_text_of(dd_view_of(res.version, sizeof res.version));
	df_text_copy(dd_slice_of(df_setting()->available_version, sizeof df_setting()->available_version), found);
	df_frame_invalidate_view(DF_VIEW_INVALID_VIEW_LAYOUT | DF_VIEW_INVALID_APP_LAYOUT);

	const df_app_version cur_ver = df_app_version_parse(df_app_version_text());
	const df_app_version avail_ver = df_app_version_parse(found);

	if (df_app_version_compare(cur_ver, avail_ver) >= 0)
	{
		char msg[DF_LINE_CAP];
		const dd_string formatted = df_format1(df_tt(DF_T_UPDATE_UP_TO_DATE_FMT), df_app_version_text(),
		                                       dd_slice_of(msg, sizeof msg));
		(void)df_dialog_message(DF_ICON_LIGHTBULB, title, formatted, NULL, NULL);
		return;
	}

	char avail_str_buf[64];
	const dd_string avail_str = df_app_version_to_string(avail_ver, dd_slice_of(avail_str_buf, sizeof avail_str_buf));
	char help_buf[DF_MESSAGE_CAP];
	const dd_string help_text = df_format2(df_tt(DF_T_UPDATE_HELP_FMT), avail_str, df_app_version_text(),
	                                       dd_slice_of(help_buf, sizeof help_buf));

	const df_dialog_spec spec = {
		.title = title,
		.icon = DF_ICON_LIGHTBULB,
		.text = help_text,
		.buttons = {DF_DIALOG_CUSTOM1, DF_DIALOG_CUSTOM2, DF_DIALOG_CUSTOM3, DF_DIALOG_CANCEL},
		.button_tip = {DF_T_UPDATE_HELP, DF_T_UPDATE_NOT_NOW_HELP, DF_T_UPDATE_MORE_INFO_HELP},
		.button_text = {df_tt(DF_T_UPDATE_INSTALL_NOW), df_tt(DF_T_UPDATE_NOT_NOW), df_tt(DF_T_UPDATE_MORE_INFO),
	                    df_tt(DF_T_BUTTON_CLOSE)},
		.default_button = DF_DIALOG_CUSTOM1,
		.width = 480.0f,
	};
	(void)df_dialog_show(&spec, on_update_offer_button, NULL);
}

static void update_check_worker(void* block)
{
	df_update_check_result* res = block;
	if (!sys_cancel_requested(&res->stop) && df_network_allowed())
	{
		web_host* host = NULL;
		const web_host_config hcfg = {.name = df_cs("diffractor.com")};
		if (web_host_create(&hcfg, df_alloc(), &host, NULL) == DD_OK)
		{
			const web_param qparams[3] = {
				{.name = df_cs("v"), .value = df_app_version_text()},
				{.name = df_cs("b"), .value = df_app_build_text()},
				{.name = df_cs("os"), .value = sys_os_name()},
			};
			const web_request req = {
				.verb = WEB_GET,
				.path = df_cs("/ver"),
				.max_response_bytes = 65536,
				.total_timeout_ms = DF_UPDATE_CHECK_TIMEOUT_MS,
				.query = {.p = qparams, .len = 3},
				.cancel = &res->stop,
			};
			uint8_t scratch_buf[4096];
			dd_arena scratch;
			dd_arena_init_growable_over(&scratch, dd_slice_of(scratch_buf, sizeof scratch_buf), df_alloc(), 4096);
			dd_pack pack = {.alloc = df_alloc()};
			const web_response* resp = NULL;
			if (web_send(host, &req, &scratch, &pack, &resp, NULL) == DD_OK && resp != NULL)
			{
				if (resp->status == 200)
				{
					const dd_view_u8 body = web_response_body(resp);
					dd_pack json_pack = {.alloc = df_alloc()};
					const txt_json* doc = NULL;
					if (txt_json_parse((dd_string){body.p, body.len}, &scratch, &json_pack, &doc, NULL) == DD_OK)
					{
						df_text_copy(dd_slice_of(res->version, sizeof res->version), df_update_version(doc));
						if (json_pack.allocated) dd_block_free(&doc->block, df_alloc());
					}
				}
				if (pack.allocated)
				{
					dd_block_free(&resp->block, df_alloc());
				}
			}
			dd_arena_free(&scratch);
			web_host_destroy(host, df_alloc());
		}
	}

	df_ui_post_parcel(&res->parcel, update_check_done_ui);
}

void df_show_update_dialog(df_view_state* s)
{
	if (df_package_updates() || update_stop != NULL)
	{
		return;
	}

	if (s != NULL)
	{
		df_view_state_pause(s);
	}

	df_update_check_result* res = dd_alloc(df_alloc(), sizeof *res);
	if (res == NULL ||
	    df_dialog_status_show(DF_ICON_LIGHTBULB, df_tt(DF_T_UPDATE_CHECKING), true, on_update_cancel, NULL) != DD_OK)
	{
		if (res != NULL) update_check_release(res);
		(void)df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_UPDATE_TITLE), df_tt(DF_T_UPDATE_CHECK_FAILED), NULL, NULL);
		return;
	}
	memset(res, 0, sizeof *res);
	update_stop = &res->stop;
	if (df_async_post_owned(DF_QUEUE_WEB, update_check_worker, res, update_check_release) != DD_OK)
	{
		update_stop = NULL;
		df_dialog_status_close();
		(void)df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_UPDATE_TITLE), df_tt(DF_T_UPDATE_CHECK_FAILED), NULL, NULL);
	}
}

/* ---- Keyboard reference dialog ------------------------------------------------------------------------------- */

enum
{
	DF_KB_ID_TITLE = 1,
	DF_KB_ID_ROWS,
	DF_KB_ID_COPY,
	DF_KB_ID_CLOSE,
	DF_KB_ID_SEARCH,
	DF_KB_ID_CATEGORIES,
	DF_KB_ID_DISMISS,
	DF_KB_MAX_ROWS = 256,
	DF_KB_MAX_SECTIONS = 16
};

typedef struct df_kb_row
{
	uint64_t key;
	dd_string keys;
	dd_string description;
	dd_string parts[7];
	uint8_t ui_state;
} df_kb_row;

typedef struct df_kb_category
{
	uint64_t key;
	dd_string title;
	uint32_t first;
	uint32_t count;
	uint8_t ui_state;
} df_kb_category;

typedef struct df_kb_view_block
{
	ui_view view;
	ui_box_state root;
	ui_label_state title;
	ui_edit_state search;
	char query[DF_NAME_CAP];
	char undo[DF_LINE_CAP];
	ui_list_state categories;
	ui_separator_state divider;
	ui_label_state heading;
	char heading_buf[DF_LINE_CAP];
	ui_label_state count;
	char count_buf[DF_NAME_CAP];
	ui_list_state rows;
	ui_separator_state bottom_sep;
	ui_button_state copy_btn;
	ui_button_state close_btn;
	ui_button_state dismiss;
} df_kb_view_block;

static const ui_field kb_category_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(df_kb_category, key)},
	{.use = UI_USE_STATE, .type = UI_TYPE_U8, .at = offsetof(df_kb_category, ui_state)},
	{.use = UI_USE_TITLE, .type = UI_TYPE_STRING, .at = offsetof(df_kb_category, title)},
};

static const ui_def kb_category_def[] = {
	{.kind = UI_ROW, .children = 1, .pad_x = 12},
	{.kind = UI_LABEL, .field = 3, .grow = 1},
};
static const ui_template kb_category_template = {.def = kb_category_def, .count = 2, .height = 34};

static const ui_field df_kb_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(df_kb_row, key)},
	{.use = UI_USE_STATE, .type = UI_TYPE_U8, .at = offsetof(df_kb_row, ui_state)},
	{.use = UI_USE_TITLE, .type = UI_TYPE_STRING, .at = offsetof(df_kb_row, description)},
	{.use = UI_USE_SUBTITLE, .type = UI_TYPE_STRING, .at = offsetof(df_kb_row, keys)},
	{.use = UI_USE_COLUMN, .type = UI_TYPE_STRING, .at = (uint32_t)offsetof(df_kb_row, parts[0])},
	{.use = UI_USE_COLUMN, .type = UI_TYPE_STRING, .at = (uint32_t)offsetof(df_kb_row, parts[1])},
	{.use = UI_USE_COLUMN, .type = UI_TYPE_STRING, .at = (uint32_t)offsetof(df_kb_row, parts[2])},
	{.use = UI_USE_COLUMN, .type = UI_TYPE_STRING, .at = (uint32_t)offsetof(df_kb_row, parts[3])},
	{.use = UI_USE_COLUMN, .type = UI_TYPE_STRING, .at = (uint32_t)offsetof(df_kb_row, parts[4])},
	{.use = UI_USE_COLUMN, .type = UI_TYPE_STRING, .at = (uint32_t)offsetof(df_kb_row, parts[5])},
	{.use = UI_USE_COLUMN, .type = UI_TYPE_STRING, .at = (uint32_t)offsetof(df_kb_row, parts[6])},
};

static const ui_def kb_row_def[] = {
	{.kind = UI_COLUMN, .children = 2},
	{.kind = UI_SEPARATOR},
	{.kind = UI_ROW, .children = 8, .grow = 1, .gap = 4, .pad_x = 4},
	{.kind = UI_LABEL, .field = 3, .width = 1, .grow = 1, .flags = UI_WRAP},
	{.kind = UI_LABEL, .field = 5, .style = UI_TEXT_BADGE},
	{.kind = UI_LABEL, .field = 6, .style = UI_TEXT_MUTED},
	{.kind = UI_LABEL, .field = 7, .style = UI_TEXT_BADGE},
	{.kind = UI_LABEL, .field = 8, .style = UI_TEXT_MUTED},
	{.kind = UI_LABEL, .field = 9, .style = UI_TEXT_BADGE},
	{.kind = UI_LABEL, .field = 10, .style = UI_TEXT_MUTED},
	{.kind = UI_LABEL, .field = 11, .style = UI_TEXT_BADGE},
};
static const ui_template kb_row_template = {.def = kb_row_def,
                                            .count = sizeof kb_row_def / sizeof kb_row_def[0],
                                            .height = 44};

static const ui_def df_kb_def[] = {
	{.kind = UI_DOCK,
     .children = 2,
     .pad = 20,
     .gap = DF_GAP_GROUP,
     .flags = UI_CAPTION,
     .state = offsetof(df_kb_view_block, root)},
	DF_DIALOG_CONTENT(4, DF_GAP_SECTION),
	{.kind = UI_EDIT,
     .id = DF_KB_ID_SEARCH,
     .style = UI_EDIT_SEARCH,
     .label = DF_T_SHORTCUT_SEARCH,
     .flags = UI_FOCUSABLE,
     .height = 38,
     .state = offsetof(df_kb_view_block, search),
     .buffer = offsetof(df_kb_view_block, query),
     .capacity = sizeof(((df_kb_view_block*)0)->query),
     .extra = offsetof(df_kb_view_block, undo),
     .extra_capacity = sizeof(((df_kb_view_block*)0)->undo)},
	{.kind = UI_ROW, .children = 3, .grow = 1, .gap = 18, .align = UI_ALIGN_STRETCH},
	{.kind = UI_LIST,
     .id = DF_KB_ID_CATEGORIES,
     .width = 174,
     .style = UI_LIST_ROUNDED,
     .flags = UI_FOCUSABLE,
     .state = offsetof(df_kb_view_block, categories)},
	{.kind = UI_SEPARATOR, .width = 1, .state = offsetof(df_kb_view_block, divider)},
	{.kind = UI_COLUMN, .children = 2, .grow = 1, .gap = DF_GAP_CONTROL},
	{.kind = UI_ROW, .children = 2, .gap = 8, .height = 32},
	{.kind = UI_LABEL,
     .grow = 1,
     .style = UI_TEXT_HEADING,
     .state = offsetof(df_kb_view_block, heading),
     .buffer = offsetof(df_kb_view_block, heading_buf),
     .capacity = sizeof(((df_kb_view_block*)0)->heading_buf)},
	{.kind = UI_LABEL,
     .style = UI_TEXT_MUTED,
     .state = offsetof(df_kb_view_block, count),
     .buffer = offsetof(df_kb_view_block, count_buf),
     .capacity = sizeof(((df_kb_view_block*)0)->count_buf)},
	{.kind = UI_LIST, .id = DF_KB_ID_ROWS, .grow = 1, .flags = UI_FOCUSABLE, .state = offsetof(df_kb_view_block, rows)},
	{.kind = UI_SEPARATOR, .state = offsetof(df_kb_view_block, bottom_sep)},
	{.kind = UI_ROW, .children = 3, .gap = 10},
	{.kind = UI_BUTTON,
     .id = DF_KB_ID_COPY,
     .label = DF_T_COPY_SHORTCUTS,
     .icon = DF_ICON_EDIT_COPY,
     .min_width = 130,
     .state = offsetof(df_kb_view_block, copy_btn)},
	{.kind = UI_SPACER, .grow = 1},
	{.kind = UI_BUTTON,
     .id = DF_KB_ID_CLOSE,
     .label = DF_T_BUTTON_CLOSE,
     .min_width = 98,
     .flags = UI_PRIMARY | UI_CANCEL,
     .state = offsetof(df_kb_view_block, close_btn)},
	{.kind = UI_ROW, .children = 2, .dock = UI_TOP, .gap = 10, .align = UI_ALIGN_CENTRE},
	{.kind = UI_LABEL,
     .id = DF_KB_ID_TITLE,
     .label = DF_T_KEYBOARD_REF_TITLE,
     .grow = 1,
     .style = UI_TEXT_HEADING,
     .state = offsetof(df_kb_view_block, title)},
	DF_DIALOG_CLOSE(df_kb_view_block, dismiss, DF_KB_ID_DISMISS, UI_NO_FOCUS),
};

typedef struct df_kb_state
{
	df_kb_view_block block;
	df_kb_row rows[DF_KB_MAX_ROWS];
	uint32_t row_count;
	df_kb_category sections[DF_KB_MAX_SECTIONS];
	uint32_t section_count;
	uint32_t category;
	uint32_t order[DF_KB_MAX_ROWS];
	char clipboard_buf[16384];
	size_t clipboard_len;
} df_kb_state;

static df_kb_state kb_state;

static int32_t cmp_cmd_by_text(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const ui_command* const ca = *(const ui_command* const*)a;
	const ui_command* const cb = *(const ui_command* const*)b;
	const dd_string ta = ca->label != 0 ? df_tt((df_text_id)ca->label) : ca->text;
	const dd_string tb = cb->label != 0 ? df_tt((df_text_id)cb->label) : cb->text;
	return txt_icmp(ta, tb);
}

static void kb_add_row(dd_string keys, dd_string desc)
{
	if (kb_state.row_count >= DF_KB_MAX_ROWS)
	{
		return;
	}
	df_kb_row* const r = &kb_state.rows[kb_state.row_count];
	memset(r, 0, sizeof *r);
	r->key = (uint64_t)(kb_state.row_count + 1);
	r->keys = df_intern(keys);
	r->description = df_intern(desc);
	/* Keep the original key names for search, accessibility and copying. Right-align the keycaps. */
	size_t end = r->keys.len;
	for (size_t part = sizeof r->parts / sizeof r->parts[0]; part > 0 && end != 0;)
	{
		size_t start = part == 1 ? 0 : end - 1;
		while (start > 0 && r->keys.p[start - 1] != '+' && r->keys.p[start - 1] != ',')
		{
			--start;
		}
		const size_t first = start + (r->keys.p[start] == ' ' ? 1u : 0u);
		r->parts[--part] = (dd_string){r->keys.p + first, end - first};
		if (start == 0)
		{
			break;
		}
		end = start - 1;
		r->parts[--part] = r->keys.p[end] == ',' ? df_cs("/") : df_cs("+");
	}
	kb_state.row_count += 1;
}

static void kb_add_section(df_command_group group, df_text_id title_id)
{
	const ui_app_def* const app = df_ui_app();
	if (app == NULL || kb_state.section_count >= DF_KB_MAX_SECTIONS)
	{
		return;
	}

	const ui_command* items[DF_COMMAND_COUNT];
	size_t item_count = 0;

	for (uint32_t i = 0; i < app->command_count && item_count < DF_COMMAND_COUNT; ++i)
	{
		const ui_command* const c = &app->commands[i];
		if (df_command_group_of((df_command)c->id) == (uint32_t)group && c->keys[0] != 0)
		{
			items[item_count++] = c;
		}
	}

	if (item_count == 0)
	{
		return;
	}

	/* Sort case-insensitively by command text. */
	for (size_t i = 1; i < item_count; ++i)
	{
		const ui_command* key = items[i];
		size_t j = i;
		while (j > 0 && cmp_cmd_by_text(NULL, &items[j - 1], &key) > 0)
		{
			items[j] = items[j - 1];
			--j;
		}
		items[j] = key;
	}

	const uint32_t first = kb_state.row_count;
	for (size_t i = 0; i < item_count; ++i)
	{
		uint8_t kbuf[128];
		const dd_string raw_desc = items[i]->label != 0 ? df_tt((df_text_id)items[i]->label) : items[i]->text;
		uint8_t dbuf[DF_LINE_CAP];
		const ui_mnemonic parsed = ui_mnemonic_parse(raw_desc, dd_slice_of(dbuf, sizeof dbuf));
		for (size_t k = 0; k < UI_COMMAND_KEYS && items[i]->keys[k] != 0; ++k)
		{
			kb_add_row(ui_key_text(items[i]->keys[k], dd_slice_of(kbuf, sizeof kbuf)), parsed.text);
		}
	}

	df_kb_category* const sec = &kb_state.sections[kb_state.section_count++];
	memset(sec, 0, sizeof *sec);
	sec->key = kb_state.section_count;
	sec->first = first;
	sec->count = kb_state.row_count - first;
	sec->title = df_tt(title_id);
}

static void kb_build_reference(void)
{
	kb_state.row_count = 0;
	kb_state.section_count = 0;

	const uint32_t basics_first = 0;
	kb_add_row(df_cs("Enter"), df_tt(DF_T_KEYBOARD_ENTER_DESC));
	kb_add_row(df_cs("Space"), df_tt(DF_T_KEYBOARD_SPACE_DESC));
	kb_add_row(df_cs("Esc"), df_tt(DF_T_KEYBOARD_ESCAPE_DESC));
	uint8_t close_keys[64];
	const ui_command* close = ui_app_command(df_ui_app(), DF_CMD_VIEW_CLOSE);
	if (close != NULL)
	{
		kb_add_row(ui_command_keys_text(close, dd_slice_of(close_keys, sizeof close_keys)),
		           df_tt(DF_T_KEYBOARD_CLOSE_DESC));
	}
	kb_add_row(df_cs("Left, Right"), df_tt(DF_T_KEYBOARD_LEFT_RIGHT_DESC));
	kb_add_row(df_cs("Up, Down"), df_tt(DF_T_KEYBOARD_UP_DOWN_DESC));
	kb_add_row(df_cs("Home, End"), df_tt(DF_T_KEYBOARD_HOME_END_DESC));
	kb_add_row(df_cs("=, -"), df_tt(DF_T_KEYBOARD_ZOOM_KEYS_DESC));
	const ui_command* const previous = ui_app_command(df_ui_app(), DF_CMD_BROWSE_PREVIOUS_ITEM_EXTEND);
	const ui_command* const next = ui_app_command(df_ui_app(), DF_CMD_BROWSE_NEXT_ITEM_EXTEND);
	if (previous != NULL && next != NULL)
	{
		char pair[256];
		uint8_t key[128];
		const dd_slice_u8 text = dd_slice_of(pair, sizeof pair);
		df_text_copy(text, ui_command_keys_text(previous, dd_slice_of(key, sizeof key)));
		df_text_append(text, df_cs(", "));
		df_text_append(text, ui_command_keys_text(next, dd_slice_of(key, sizeof key)));
		kb_add_row(df_cs(pair), df_tt(DF_T_KEYBOARD_EXTEND_DESC));
	}

	df_kb_category* const basics = &kb_state.sections[kb_state.section_count++];
	memset(basics, 0, sizeof *basics);
	basics->key = 1;
	basics->ui_state = UI_ITEM_SELECTED | UI_ITEM_FOCUSED;
	kb_state.category = 0;
	basics->first = basics_first;
	basics->count = kb_state.row_count - basics_first;
	basics->title = df_tt(DF_T_KEYBOARD_BASICS_TITLE);

	kb_add_section(DF_CMD_GROUP_NAVIGATION, DF_T_KEYBOARD_NAVIGATION_TITLE);
	kb_add_section(DF_CMD_GROUP_SELECTION, DF_T_KEYBOARD_SELECTION_TITLE);
	kb_add_section(DF_CMD_GROUP_OPEN, DF_T_KEYBOARD_OPEN_TITLE);
	kb_add_section(DF_CMD_GROUP_FILE_MANAGEMENT, DF_T_KEYBOARD_FILE_MANAGEMENT_TITLE);
	kb_add_section(DF_CMD_GROUP_EDIT_ITEM, DF_T_KEYBOARD_EDIT_TITLE);
	kb_add_section(DF_CMD_GROUP_MEDIA_PLAYBACK, DF_T_KEYBOARD_PLAYBACK_TITLE);
	kb_add_section(DF_CMD_GROUP_RATE_FLAG, DF_T_KEYBOARD_RATE_LABEL_TITLE);
	kb_add_section(DF_CMD_GROUP_GROUP_BY, DF_T_KEYBOARD_GROUP_TITLE);
	kb_add_section(DF_CMD_GROUP_SORT_BY, DF_T_COMMAND_VIEW_SORT);
	kb_add_section(DF_CMD_GROUP_TOOLS, DF_T_KEYBOARD_TOOLS_TITLE);
	kb_add_section(DF_CMD_GROUP_OPTIONS, DF_T_OPTIONS_TITLE);
	kb_add_section(DF_CMD_GROUP_HELP, DF_T_KEYBOARD_HELP_TITLE);

	dd_slice_u8 out = dd_slice_of(kb_state.clipboard_buf, sizeof kb_state.clipboard_buf);
	kb_state.clipboard_buf[0] = 0;
	df_text_copy(out, df_tt(DF_T_KEYBOARD_REF_TITLE));
	df_text_append(out, df_cs("\r\n"));
	for (uint32_t s = 0; s < kb_state.section_count; ++s)
	{
		const df_kb_category* const sec = &kb_state.sections[s];
		df_text_append(out, df_cs("\r\n"));
		df_text_append(out, sec->title);
		df_text_append(out, df_cs("\r\n"));
		for (uint32_t r = 0; r < sec->count; ++r)
		{
			const df_kb_row* const row = &kb_state.rows[sec->first + r];
			df_text_append(out, df_cs("\t"));
			df_text_append(out, row->keys);
			df_text_append(out, df_cs("\t"));
			df_text_append(out, row->description);
			df_text_append(out, df_cs("\r\n"));
		}
	}
	kb_state.clipboard_len = strlen(kb_state.clipboard_buf);
}

static void kb_filter(ui_view* view)
{
	df_kb_view_block* const block = &kb_state.block;
	const dd_string query = df_cs(block->query);
	const df_kb_category* const category = &kb_state.sections[kb_state.category];
	uint32_t count = 0;
	const uint32_t first = query.len == 0 ? category->first : 0;
	const uint32_t end = query.len == 0 ? first + category->count : kb_state.row_count;
	for (uint32_t i = first; i < end; ++i)
	{
		const df_kb_row* const row = &kb_state.rows[i];
		size_t at = 0;
		if (query.len == 0 || txt_ifind(row->description, query, &at) || txt_ifind(row->keys, query, &at))
		{
			kb_state.order[count++] = i;
		}
	}
	const dd_string heading = query.len == 0 ? category->title
	                                         : df_tt(count == 0 ? DF_T_SHORTCUT_EMPTY : DF_T_SHORTCUT_RESULTS);
	df_text_copy(dd_slice_of(block->heading_buf, sizeof block->heading_buf), heading);
	(void)df_format_plural(DF_P_SHORTCUTS_FMT, count, 0, dd_slice_of(block->count_buf, sizeof block->count_buf));
	const ui_binding rows = {
		.fields = df_kb_fields,
		.field_count = sizeof df_kb_fields / sizeof df_kb_fields[0],
		.records = kb_state.rows,
		.count = kb_state.row_count,
		.stride = sizeof kb_state.rows[0],
		.order = kb_state.order,
		.order_count = count,
		.templates = &kb_row_template,
		.template_count = 1,
	};
	const dd_status st = ui_bind(view, DF_KB_ID_ROWS, rows);
	if (st != DD_OK)
	{
		df_log(df_cs("keyboard shortcuts binding"), dd_status_name(st));
	}
	else if (count != 0)
	{
		ui_reveal(view, DF_KB_ID_ROWS, kb_state.rows[kb_state.order[0]].key);
	}
	ui_update_view(view);
}

static uint32_t kb_dialog_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)app;
	(void)reply;
	switch (e->type)
	{
	case UI_EV_CHANGE:
		if (e->id == DF_KB_ID_SEARCH)
		{
			kb_filter(view);
			return UI_DONE;
		}
		return UI_DEFAULT;
	case UI_EV_SELECT:
	case UI_EV_OPEN:
		if (e->id == DF_KB_ID_CATEGORIES && e->item > 0 && e->item <= kb_state.section_count)
		{
			kb_state.category = (uint32_t)e->item - 1;
			(void)ui_set_text(view, DF_KB_ID_SEARCH, df_string_empty());
			kb_filter(view);
			return UI_DONE;
		}
		return UI_DEFAULT;
	case UI_EV_PRESS:
		if (e->id == DF_KB_ID_COPY)
		{
			const pf_clip_data clip = {
				.text = (dd_string){(const uint8_t*)kb_state.clipboard_buf, kb_state.clipboard_len}};
			(void)pf_clipboard_set(&clip);
			return UI_DONE;
		}
		if (e->id == DF_KB_ID_CLOSE || e->id == DF_KB_ID_DISMISS)
		{
			ui_view_close(view);
			return UI_DONE;
		}
		return UI_DEFAULT;
	case UI_EV_KEY:
		if (e->in.input.kind == UI_IN_KEY_DOWN && e->in.input.key == UI_KEY_ESCAPE)
		{
			ui_view_close(view);
			return UI_DONE;
		}
		return UI_DEFAULT;
	case UI_EV_CANCEL: ui_view_close(view); return UI_DONE;
	case UI_EV_CLOSED: df_dialog_untrack(view); return UI_DONE;
	default: return UI_DEFAULT;
	}
}

void df_show_keyboard_reference(void)
{
	ui_window* const w = df_dialog_window();
	if (w == NULL)
	{
		return;
	}

	kb_build_reference();

	memset(&kb_state.block, 0, sizeof kb_state.block);
	kb_state.block.view.def = df_kb_def;
	kb_state.block.view.count = (uint32_t)(sizeof df_kb_def / sizeof df_kb_def[0]);
	kb_state.block.view.size = (uint32_t)sizeof kb_state.block;
	kb_state.block.view.name = df_cs("keyboard_reference");

	const ui_dialog_desc desc = {
		.title = df_tt(DF_T_KEYBOARD_REF_TITLE),
		.size = {808.0f, 660.0f},
		.flags = UI_DIALOG_MODAL | UI_DIALOG_RESIZABLE | UI_DIALOG_DRAWN_CAPTION,
	};

	if (ui_dialog_show(w, &kb_state.block.view, kb_dialog_fn, NULL, &desc) == DD_OK)
	{
		df_dialog_track(&kb_state.block.view, false);
		const ui_binding binding = {
			.fields = kb_category_fields,
			.field_count = sizeof kb_category_fields / sizeof kb_category_fields[0],
			.records = kb_state.sections,
			.count = kb_state.section_count,
			.stride = sizeof kb_state.sections[0],
			.templates = &kb_category_template,
			.template_count = 1,
		};
		const dd_status bind_st = ui_bind(&kb_state.block.view, DF_KB_ID_CATEGORIES, binding);
		if (bind_st != DD_OK)
		{
			df_log(df_cs("keyboard categories binding"), dd_status_name(bind_st));
		}
		kb_filter(&kb_state.block.view);
		(void)ui_focus(&kb_state.block.view, DF_KB_ID_SEARCH);
	}
}

/* ---- Send diagnostics & About dialog ------------------------------------------------------------------------- */

enum
{
	/* The longest a report may take in all, as a crash report's: its logs can be large, and the link slow. */
	DF_SEND_INFO_TIMEOUT_MS = 5 * 60 * 1000
};

typedef struct df_send_info_payload
{
	df_ui_parcel parcel;
	sys_cancel stop;
	bool sent;
	char info[DF_MESSAGE_CAP];
} df_send_info_payload;

typedef struct df_send_info_paths
{
	char log[DF_PATH_CAP];
	char previous[DF_PATH_CAP];
	char zip[DF_PATH_CAP];
	char copy[DF_PATH_CAP];
} df_send_info_paths;

static void show_send_info_result(bool sent)
{
	(void)df_dialog_message(sent ? DF_ICON_SUPPORT : DF_ICON_ERROR, df_tt(DF_T_SUPPORT),
	                        df_tt(sent ? DF_T_DIAGNOSTICS_SENT : DF_T_DIAGNOSTICS_SEND_FAILED), NULL, NULL);
}

static bool path_exists(dd_string path)
{
	sys_path_state st = {0};
	return sys_path_state_get(path, &st, NULL) == DD_OK && st.presence != SYS_PRESENCE_NOT_FOUND &&
	       st.presence != SYS_PRESENCE_UNKNOWN;
}

static void send_info_payload_release(void* block)
{
	df_send_info_payload* p = (df_send_info_payload*)block;
	dd_free(df_alloc(), p, sizeof *p);
}

static void send_info_done_ui(df_ui_parcel* parcel)
{
	df_send_info_payload* p = (df_send_info_payload*)parcel;
	const bool stale = send_info_stop != &p->stop;
	const bool sent = p->sent;
	send_info_payload_release(p);
	if (!stale)
	{
		send_info_stop = NULL;
		df_dialog_status_close();
		show_send_info_result(sent);
	}
}

static void on_send_info_cancel(void* ctx, uint32_t button)
{
	(void)ctx;
	(void)button;
	stop_web_job(&send_info_stop);
}

static void send_info_worker(void* block)
{
	df_send_info_payload* p = (df_send_info_payload*)block;

	const dd_allocator* alloc = df_alloc();
	const bool wanted = !sys_cancel_requested(&p->stop) && df_network_allowed();
	df_send_info_paths* paths = wanted ? dd_alloc(alloc, sizeof *paths) : NULL;
	if (paths != NULL)
	{
		memset(paths, 0, sizeof *paths);
		uint8_t folder_buf[DF_PATH_CAP];
		dd_string data_folder = df_cs("");

		if (pf_app_data_folder(dd_slice_of(folder_buf, sizeof folder_buf), &data_folder) == DD_OK)
		{
			char name[64];
			(void)df_path_combine(data_folder, df_cs("diffractor.log"), dd_slice_of(paths->log, sizeof paths->log));
			(void)df_path_combine(data_folder, df_cs("diffractor.previous.log"),
			                      dd_slice_of(paths->previous, sizeof paths->previous));
			snprintf(name, sizeof name, "crash_send_%u.zip", sys_process_id());
			(void)df_path_combine(data_folder, df_cs(name), dd_slice_of(paths->zip, sizeof paths->zip));
			snprintf(name, sizeof name, "log_copy_%u.log", sys_process_id());
			(void)df_path_combine(data_folder, df_cs(name), dd_slice_of(paths->copy, sizeof paths->copy));
		}

		const dd_string log_s = df_cs(paths->log);
		const dd_string prev_s = df_cs(paths->previous);
		const dd_string zip_s = df_cs(paths->zip);
		const dd_string copy_s = df_cs(paths->copy);

		if (log_s.len > 0 && path_exists(log_s))
		{
			uint8_t copy_buf[4096];
			dd_arena copy_scratch;
			dd_arena_init_growable_over(&copy_scratch, dd_slice_of(copy_buf, sizeof copy_buf), df_alloc(), 4096);
			sys_transfer_result xfer = {0};
			(void)sys_copy_file(log_s, copy_s, NULL, &copy_scratch, &xfer, NULL);
			dd_arena_free(&copy_scratch);
		}

		df_zip_file z = {0};
		bool has_zip = false;
		if (zip_s.len > 0 && df_zip_create(&z, zip_s) == DD_OK)
		{
			if (path_exists(copy_s))
			{
				(void)df_zip_add_file(&z, copy_s, df_cs("diffractor.log"));
			}
			if (path_exists(prev_s))
			{
				(void)df_zip_add_file(&z, prev_s, df_cs("diffractor.previous.log"));
			}
			has_zip = (df_zip_close(&z) == DD_OK);
		}

		df_array zip_bytes;
		df_array_init(&zip_bytes, 1);
		if (has_zip)
		{
			(void)df_read_text_file(zip_s, (uint64_t)10 * 1024 * 1024, &zip_bytes);
		}

		const web_param fields[6] = {
			{.name = df_cs("message"), .value = df_text_of(dd_view_of(p->info, sizeof p->info))},
			{.name = df_cs("version"), .value = sys_os_name()},
			{.name = df_cs("diffractor"), .value = df_app_version_text()},
			{.name = df_cs("build"), .value = df_app_build_text()},
			{.name = df_cs("subject"), .value = df_cs("Diffractor LOG")},
			{.name = df_cs("submit"), .value = df_cs("Send Report")},
		};
		const web_form form = {
			.fields = {.p = fields, .len = 6},
			.file_field = zip_bytes.count > 0 ? df_cs("ff") : df_cs(""),
			.file_name = zip_bytes.count > 0 ? df_cs("logs.zip") : df_cs(""),
			.file = {zip_bytes.p, zip_bytes.count},
		};

		size_t needed = 0;
		web_form_body fbody = {0};
		(void)web_form_encode(&form, (dd_slice_u8){NULL, 0}, &fbody, &needed);
		uint8_t* const body_buf = needed > 0 ? (uint8_t*)dd_alloc(df_alloc(), needed) : NULL;
		if (body_buf != NULL && web_form_encode(&form, dd_slice_of(body_buf, needed), &fbody, &needed) == DD_OK)
		{
			web_host* host = NULL;
			const web_host_config hcfg = {.name = df_cs("diffractor.com")};
			if (web_host_create(&hcfg, df_alloc(), &host, NULL) == DD_OK)
			{
				const web_param hdr = {.name = df_cs("Content-Type"), .value = fbody.content_type};
				const web_request req = {
					.verb = WEB_POST,
					.path = df_cs("/crash"),
					.headers = {.p = &hdr, .len = 1},
					.body = fbody.body,
					.total_timeout_ms = DF_SEND_INFO_TIMEOUT_MS,
					.cancel = &p->stop,
				};
				uint8_t sbuf[4096];
				dd_arena scratch;
				dd_arena_init_growable_over(&scratch, dd_slice_of(sbuf, sizeof sbuf), df_alloc(), 4096);
				dd_pack pack = {.alloc = df_alloc()};
				const web_response* resp = NULL;
				if (web_send(host, &req, &scratch, &pack, &resp, NULL) == DD_OK && resp != NULL)
				{
					p->sent = resp->status >= 200 && resp->status < 300;
					if (pack.allocated)
					{
						dd_block_free(&resp->block, df_alloc());
					}
				}
				dd_arena_free(&scratch);
				web_host_destroy(host, df_alloc());
			}
		}
		if (body_buf != NULL)
		{
			dd_free(df_alloc(), body_buf, needed);
		}
		df_array_free(&zip_bytes);
		if (path_exists(copy_s))
		{
			(void)sys_path_delete(copy_s, NULL);
		}
		if (path_exists(zip_s))
		{
			(void)sys_path_delete(zip_s, NULL);
		}
		dd_free(alloc, paths, sizeof *paths);
	}

	df_ui_post_parcel(&p->parcel, send_info_done_ui);
}

void df_send_info(const df_view_state* s)
{
	if (send_info_stop != NULL)
	{
		return;
	}
	df_send_info_payload* const p = (df_send_info_payload*)dd_alloc(df_alloc(), sizeof *p);
	if (p == NULL)
	{
		show_send_info_result(false);
		return;
	}
	memset(p, 0, sizeof *p);

	if (s != NULL && s->item_index != NULL)
	{
		df_array pairs;
		df_array_init(&pairs, sizeof(df_app_info_pair));
		if (df_frame_calc_app_info(s->item_index, true, &pairs) == DD_OK)
		{
			const dd_slice_u8 dst = dd_slice_of((uint8_t*)p->info, sizeof p->info);
			p->info[0] = 0;
			for (size_t i = 0; i < pairs.count; ++i)
			{
				const df_app_info_pair* pair = (const df_app_info_pair*)df_array_at(&pairs, i);
				df_text_append(dst, pair->key);
				df_text_append(dst, df_cs(" "));
				df_text_append(dst, df_text_of(dd_view_of(pair->value, sizeof pair->value)));
				df_text_append(dst, df_cs("\n"));
			}
		}
		df_array_free(&pairs);
	}

	if (df_dialog_status_show(DF_ICON_SUPPORT, df_tt(DF_T_SUPPORT), true, on_send_info_cancel, NULL) != DD_OK)
	{
		send_info_payload_release(p);
		show_send_info_result(false);
		return;
	}
	send_info_stop = &p->stop;
	if (df_async_post_owned(DF_QUEUE_WEB, send_info_worker, p, send_info_payload_release) != DD_OK)
	{
		send_info_stop = NULL;
		df_dialog_status_close();
		show_send_info_result(false);
	}
}

enum
{
	DF_ABOUT_ID_VERSION = 1,
	DF_ABOUT_ID_DOCS,
	DF_ABOUT_ID_RELEASES,
	DF_ABOUT_ID_KEYBOARD,
	DF_ABOUT_ID_DONATE,
	DF_ABOUT_ID_SUPPORT,
	DF_ABOUT_ID_SEND_INFO,
	DF_ABOUT_ID_CLOSE,
	DF_ABOUT_ID_LOGO,
	DF_ABOUT_ID_DISMISS
};

typedef struct df_about_view_block
{
	ui_view view;
	ui_box_state root;
	ui_canvas_state logo;
	ui_label_state caption;
	ui_label_state title;
	ui_label_state version;
	char version_buf[DF_LINE_CAP];
	ui_separator_state top_sep;
	ui_icon_state doc_icon;
	ui_icon_state doc_arrow;
	ui_button_state docs_link;
	ui_button_state releases_link;
	ui_label_state about_info;
	ui_icon_state kb_icon;
	ui_icon_state kb_arrow;
	ui_button_state kb_link;
	ui_separator_state donate_sep;
	ui_label_state donate_title;
	ui_label_state donate_help;
	ui_button_state donate_link;
	ui_icon_state support_icon;
	ui_icon_state support_arrow;
	ui_button_state support_link;
	ui_separator_state diagnostics_sep;
	ui_label_state diagnostics;
	ui_label_state send_info_help;
	ui_button_state send_info_btn;
	ui_separator_state bottom_sep;
	ui_button_state close_btn;
	ui_button_state dismiss;
} df_about_view_block;

static const ui_def df_about_def[] = {
	{.kind = UI_DOCK,
     .children = 2,
     .pad = 20,
     .gap = DF_GAP_GROUP,
     .flags = UI_CAPTION,
     .state = offsetof(df_about_view_block, root)},
	DF_DIALOG_CONTENT(10, DF_GAP_SECTION),
	{.kind = UI_ROW, .children = 3, .gap = 16, .pad_y = 8},
	{.kind = UI_CANVAS,
     .id = DF_ABOUT_ID_LOGO,
     .width = 60,
     .height = 60,
     .state = offsetof(df_about_view_block, logo)},
	{.kind = UI_COLUMN, .children = 2, .grow = 1, .gap = DF_GAP_COMPACT},
	{.kind = UI_LABEL,
     .text = DD_STR("Diffractor"),
     .style = UI_TEXT_MEGA,
     .state = offsetof(df_about_view_block, title)},
	{.kind = UI_LABEL,
     .id = DF_ABOUT_ID_VERSION,
     .style = UI_TEXT_MUTED,
     .flags = UI_WRAP,
     .state = offsetof(df_about_view_block, version),
     .buffer = offsetof(df_about_view_block, version_buf),
     .capacity = sizeof(((df_about_view_block*)0)->version_buf)},
	{.kind = UI_BUTTON,
     .id = DF_ABOUT_ID_RELEASES,
     .label = DF_T_RELEASES,
     .align = UI_ALIGN_END,
     .style = UI_BUTTON_LINK,
     .state = offsetof(df_about_view_block, releases_link)},
	{.kind = UI_LABEL, .label = DF_T_ABOUT_INFO, .flags = UI_WRAP, .state = offsetof(df_about_view_block, about_info)},
	{.kind = UI_SEPARATOR, .state = offsetof(df_about_view_block, top_sep)},
	{.kind = UI_COLUMN, .children = 3, .gap = DF_GAP_CONTROL},
	{.kind = UI_ROW, .children = 3, .gap = 14, .height = 40},
	{.kind = UI_ICON,
     .width = 20,
     .height = 20,
     .icon = DF_ICON_QUESTION,
     .state = offsetof(df_about_view_block, doc_icon)},
	{.kind = UI_BUTTON,
     .id = DF_ABOUT_ID_DOCS,
     .label = DF_T_DOCUMENTATION,
     .grow = 1,
     .height = 40,
     .style = UI_BUTTON_LINK,
     .state = offsetof(df_about_view_block, docs_link)},
	{.kind = UI_ICON,
     .icon = DF_ICON_OPEN_ONE,
     .width = 16,
     .height = 16,
     .state = offsetof(df_about_view_block, doc_arrow)},
	{.kind = UI_ROW, .children = 3, .gap = 14, .height = 40},
	{.kind = UI_ICON,
     .width = 20,
     .height = 20,
     .icon = DF_ICON_KEYBOARD,
     .state = offsetof(df_about_view_block, kb_icon)},
	{.kind = UI_BUTTON,
     .id = DF_ABOUT_ID_KEYBOARD,
     .label = DF_T_KEYBOARD_REF_TITLE,
     .grow = 1,
     .height = 40,
     .style = UI_BUTTON_LINK,
     .state = offsetof(df_about_view_block, kb_link)},
	{.kind = UI_ICON,
     .icon = DF_ICON_RIGHT,
     .width = 16,
     .height = 16,
     .state = offsetof(df_about_view_block, kb_arrow)},
	{.kind = UI_ROW, .children = 3, .gap = 14, .height = 40},
	{.kind = UI_ICON,
     .width = 20,
     .height = 20,
     .icon = DF_ICON_SUPPORT,
     .state = offsetof(df_about_view_block, support_icon)},
	{.kind = UI_BUTTON,
     .id = DF_ABOUT_ID_SUPPORT,
     .label = DF_T_HELP_MORE_INFO,
     .grow = 1,
     .height = 40,
     .style = UI_BUTTON_LINK,
     .state = offsetof(df_about_view_block, support_link)},
	{.kind = UI_ICON,
     .icon = DF_ICON_OPEN_ONE,
     .width = 16,
     .height = 16,
     .state = offsetof(df_about_view_block, support_arrow)},
	{.kind = UI_SEPARATOR, .state = offsetof(df_about_view_block, diagnostics_sep)},
	{.kind = UI_ROW, .children = 2, .gap = 14},
	{.kind = UI_COLUMN, .children = 2, .grow = 1, .gap = DF_GAP_COMPACT},
	{.kind = UI_LABEL,
     .label = DF_T_DIAGNOSTICS,
     .style = UI_TEXT_STRONG,
     .state = offsetof(df_about_view_block, diagnostics)},
	{.kind = UI_LABEL,
     .label = DF_T_HELP_SEND_INFO,
     .style = UI_TEXT_MUTED,
     .flags = UI_WRAP,
     .state = offsetof(df_about_view_block, send_info_help)},
	{.kind = UI_BUTTON,
     .id = DF_ABOUT_ID_SEND_INFO,
     .label = DF_T_SEND_LOGS,
     .min_width = 106,
     .state = offsetof(df_about_view_block, send_info_btn)},
	{.kind = UI_SEPARATOR, .state = offsetof(df_about_view_block, donate_sep)},
	{.kind = UI_ROW, .children = 2, .gap = 14},
	{.kind = UI_COLUMN, .children = 2, .grow = 1, .gap = DF_GAP_COMPACT},
	{.kind = UI_LABEL,
     .label = DF_T_SUPPORT_DIFFRACTOR,
     .style = UI_TEXT_STRONG,
     .state = offsetof(df_about_view_block, donate_title)},
	{.kind = UI_LABEL,
     .label = DF_T_DONATE_HELP,
     .style = UI_TEXT_MUTED,
     .flags = UI_WRAP,
     .state = offsetof(df_about_view_block, donate_help)},
	{.kind = UI_BUTTON,
     .id = DF_ABOUT_ID_DONATE,
     .label = DF_T_DONATE,
     .style = UI_BUTTON_LINK,
     .state = offsetof(df_about_view_block, donate_link)},
	{.kind = UI_SEPARATOR, .state = offsetof(df_about_view_block, bottom_sep)},
	{.kind = UI_ROW, .children = 1, .align = UI_JUSTIFY_END},
	{.kind = UI_BUTTON,
     .id = DF_ABOUT_ID_CLOSE,
     .label = DF_T_BUTTON_CLOSE,
     .min_width = 98,
     .flags = UI_PRIMARY | UI_CANCEL,
     .state = offsetof(df_about_view_block, close_btn)},
	{.kind = UI_ROW, .children = 2, .dock = UI_TOP, .gap = 10, .align = UI_ALIGN_CENTRE},
	{.kind = UI_LABEL,
     .label = DF_T_ABOUT_TITLE,
     .grow = 1,
     .style = UI_TEXT_HEADING,
     .state = offsetof(df_about_view_block, caption)},
	DF_DIALOG_CLOSE(df_about_view_block, dismiss, DF_ABOUT_ID_DISMISS, UI_NO_FOCUS),
};

typedef struct df_about_state
{
	df_about_view_block block;
	df_app_logo logo;
	df_view_state* s;
} df_about_state;

static df_about_state about_state;

static uint32_t about_dialog_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)app;
	(void)reply;
	switch (e->type)
	{
	case UI_EV_OPENED:
		df_app_logo_init(&about_state.logo, false, false, 1.0);
		df_app_logo_set_text(&about_state.logo, (dd_string){0});
		return UI_DONE;
	case UI_EV_PAINT:
		if (e->id == DF_ABOUT_ID_LOGO)
		{
			df_app_logo_paint(&about_state.logo, &e->in.paint, about_state.block.logo.control.bounds, (draw_color){0},
			                  1.0f);
			return UI_DONE;
		}
		return UI_DEFAULT;
	case UI_EV_PRESS:
		if (e->id == DF_ABOUT_ID_DOCS)
		{
			(void)sys_open_url(DF_DOCS_URL, NULL);
			return UI_DONE;
		}
		if (e->id == DF_ABOUT_ID_RELEASES)
		{
			(void)sys_open_url(DF_RELEASES_URL, NULL);
			return UI_DONE;
		}
		if (e->id == DF_ABOUT_ID_KEYBOARD)
		{
			df_show_keyboard_reference();
			return UI_DONE;
		}
		if (e->id == DF_ABOUT_ID_DONATE)
		{
			(void)sys_open_url(DF_DONATE_URL, NULL);
			return UI_DONE;
		}
		if (e->id == DF_ABOUT_ID_SUPPORT)
		{
			(void)sys_open_url(DF_SUPPORT_URL, NULL);
			return UI_DONE;
		}
		if (e->id == DF_ABOUT_ID_SEND_INFO)
		{
			df_send_info(about_state.s);
			return UI_DONE;
		}
		if (e->id == DF_ABOUT_ID_CLOSE || e->id == DF_ABOUT_ID_DISMISS)
		{
			ui_view_close(view);
			return UI_DONE;
		}
		return UI_DEFAULT;
	case UI_EV_KEY:
		if (e->in.input.kind == UI_IN_KEY_DOWN && (e->in.input.key == UI_KEY_ESCAPE || e->in.input.key == UI_KEY_ENTER))
		{
			ui_view_close(view);
			return UI_DONE;
		}
		return UI_DEFAULT;
	case UI_EV_CLOSED:
		df_app_logo_free_graphics_resources(&about_state.logo);
		df_dialog_untrack(view);
		return UI_DONE;
	default: return UI_DEFAULT;
	}
}

void df_about_invoke(df_view_state* s)
{
	ui_window* const w = df_dialog_window();
	if (w == NULL)
	{
		return;
	}

	if (s != NULL)
	{
		df_view_state_pause(s);
	}
	about_state.s = s;

	memset(&about_state.block, 0, sizeof about_state.block);
	about_state.block.view.def = df_about_def;
	about_state.block.view.count = (uint32_t)(sizeof df_about_def / sizeof df_about_def[0]);
	about_state.block.view.size = (uint32_t)sizeof about_state.block;
	about_state.block.view.name = df_cs("about");
	const df_fmt_arg version[] = {df_arg_text(df_app_version_text()), df_arg_text(df_app_build_text())};
	(void)df_format(df_tt(DF_T_ABOUT_VERSION_FMT), (df_fmt_args){version, 2},
	                dd_slice_of(about_state.block.version_buf, sizeof about_state.block.version_buf));

	const ui_dialog_desc desc = {
		.title = df_tt(DF_T_COMMAND_VIEW_HELP),
		.size = {532.0f, 0.0f},
		.flags = UI_DIALOG_MODAL | UI_DIALOG_DRAWN_CAPTION,
	};

	if (ui_dialog_show(w, &about_state.block.view, about_dialog_fn, NULL, &desc) == DD_OK)
	{
		df_dialog_track(&about_state.block.view, false);
		ui_update_view(&about_state.block.view);
		(void)ui_focus(&about_state.block.view, DF_ABOUT_ID_CLOSE);
	}
}

/* ---- Index maintenance dialog -------------------------------------------------------------------------------- */

static dd_string format_index_text(df_index_state* index, uint64_t database_size, dd_slice_u8 out)
{
	if (index == NULL)
	{
		return df_text_copy(out, df_cs(""));
	}
	const df_file_group_histogram fg = df_index_state_file_types(index);
	const df_count_and_size total = df_file_group_histogram_total_items(&fg);
	const df_fmt_arg args[2] = {
		df_arg_size(database_size),
		df_arg_count((int64_t)total.count),
	};
	return df_format(df_tt(DF_T_INDEX_SIZE_FMT), (df_fmt_args){args, 2}, out);
}

typedef struct df_maint_form_data
{
	uint8_t is_reset;
} df_maint_form_data;

typedef struct df_maint_state
{
	const df_view_state* s;
	df_cancel cancel;
	uint32_t gen;
	bool active;
	df_maint_form_data form;
} df_maint_state;

static df_maint_state maint_state;

typedef struct df_db_check_result
{
	uint32_t gen;
	bool has_errors;
} df_db_check_result;

typedef struct df_db_run_result
{
	bool is_reset;
	bool failed;
	char error[DF_LINE_CAP];
} df_db_run_result;

static const ui_form_field df_maint_fields[] = {
	{.label = DF_T_RESET_DATABASE,
     .type = UI_TYPE_BOOL,
     .at = offsetof(df_maint_form_data, is_reset),
     .size = sizeof(uint8_t)},
};

static void maint_run_result_free(void* block)
{
	dd_free(df_alloc(), block, sizeof(df_db_run_result));
}

static void maint_run_done_ui(void* block)
{
	const df_db_run_result* res = (const df_db_run_result*)block;
	df_dialog_status_close();

	if (!res->failed)
	{
		df_frame_invalidate_view(res->is_reset ? DF_VIEW_INVALID_INDEX_REBUILD : DF_VIEW_INVALID_INDEX);
	}
	else
	{
		(void)df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_INDEX_MAINTENANCE_TITLE), df_cs(res->error), NULL, NULL);
	}
	maint_run_result_free(block);
}

/* The result could not be made: the status closes and the index is read again, whatever the maintenance did. */
static void maint_run_lost_ui(dd_view_u8 payload)
{
	uint8_t is_reset = 0;
	if (payload.len == sizeof is_reset)
	{
		memcpy(&is_reset, payload.p, sizeof is_reset);
	}
	df_dialog_status_close();
	df_frame_invalidate_view(is_reset != 0 ? DF_VIEW_INVALID_INDEX_REBUILD : DF_VIEW_INVALID_INDEX);
}

static void maint_run_worker(dd_view_u8 payload)
{
	uint8_t is_reset = 0;
	if (payload.len == sizeof is_reset)
	{
		memcpy(&is_reset, payload.p, sizeof is_reset);
	}

	df_database* const db = df_app_database();
	dd_error err = {0};
	const bool failed = db != NULL && df_database_maintenance(db, is_reset != 0, &err) != DD_OK;

	df_db_run_result* res = (df_db_run_result*)dd_alloc(df_alloc(), sizeof(df_db_run_result));
	if (res == NULL)
	{
		/* plain data: undelivered only with the window gone */
		(void)df_ui_post(maint_run_lost_ui, DF_PAYLOAD(is_reset));
		return;
	}
	memset(res, 0, sizeof *res);
	res->is_reset = (is_reset != 0);
	res->failed = failed;
	if (failed)
	{
		(void)df_text_copy(dd_slice_of((uint8_t*)res->error, sizeof res->error), df_cs(err.text));
	}

	/* Refused, the result is released: the window it would report to is gone. */
	(void)df_ui_post_owned(maint_run_done_ui, res, maint_run_result_free);
}

static void on_maint_confirm(void* ctx, uint32_t button)
{
	(void)ctx;
	if (button != DF_DIALOG_OK)
	{
		return;
	}
	const uint8_t is_reset = maint_state.form.is_reset;
	(void)df_dialog_status_show(DF_ICON_STAR, df_tt(is_reset != 0 ? DF_T_RESETTING : DF_T_DEFRAGMENTING), false, NULL,
	                            NULL);
	if (df_async_post(DF_QUEUE_DATABASE, maint_run_worker, DF_PAYLOAD(is_reset)) != DD_OK)
	{
		df_dialog_status_close();
	}
}

static void on_maint_check_cancel(void* ctx, uint32_t button)
{
	(void)ctx;
	(void)button;
	maint_state.active = false;
	(void)df_cancel_begin(&maint_state.cancel);
}

static void maint_check_done_ui(dd_view_u8 payload)
{
	if (payload.len != sizeof(df_db_check_result))
	{
		return;
	}
	df_db_check_result res;
	memcpy(&res, payload.p, sizeof res);

	if (!maint_state.active || df_cancelled(&maint_state.cancel, res.gen))
	{
		return;
	}

	maint_state.active = false;
	df_dialog_status_close();

	const dd_string title = df_tt(DF_T_INDEX_MAINTENANCE_TITLE);

	df_index_state* index = maint_state.s != NULL ? maint_state.s->item_index : NULL;
	df_index_database_stats stats = {0};
	if (index != NULL)
	{
		df_index_state_get_database_stats(index, &stats);
	}
	char size_buf[DF_LINE_CAP];
	const dd_string size_text = format_index_text(index, stats.size, dd_slice_of(size_buf, sizeof size_buf));
	const dd_string db_path = df_cs(stats.path);

	char body_buf[DF_MESSAGE_CAP];
	dd_slice_u8 body = dd_slice_of(body_buf, sizeof body_buf);
	body_buf[0] = 0;
	df_text_append(body, df_tt(DF_T_DEFRAGMENT_AND_COMPACT));
	df_text_append(body, df_cs("\n\n"));
	df_text_append(body, size_text);
	if (db_path.len > 0)
	{
		df_text_append(body, df_cs("\n"));
		df_text_append(body, db_path);
	}
	df_text_append(body, df_cs("\n\n"));
	df_text_append(body, df_tt(DF_T_INDEX_MAINTENANCE_HELP));
	if (res.has_errors)
	{
		df_text_append(body, df_cs("\n\n"));
		df_text_append(body, df_tt(DF_T_INDEX_MAINTENANCE_RESET_RECOMMENDED));
	}

	maint_state.form.is_reset = 0;
	const df_dialog_spec spec = {
		.title = title,
		.icon = DF_ICON_SETTINGS,
		.text = df_cs(body_buf),
		.form_fields = df_maint_fields,
		.form_field_count = 1,
		.form_struct = &maint_state.form,
		.buttons = {DF_DIALOG_OK, DF_DIALOG_CANCEL, 0, 0},
		.default_button = DF_DIALOG_OK,
		.width = 480.0f,
	};
	(void)df_dialog_show(&spec, on_maint_confirm, NULL);
}

static void maint_check_worker(dd_view_u8 payload)
{
	df_db_check_result res;
	memset(&res, 0, sizeof res);
	if (payload.len == sizeof res.gen)
	{
		memcpy(&res.gen, payload.p, sizeof res.gen);
	}
	const df_database* const db = df_app_database();
	if (db != NULL)
	{
		res.has_errors = df_database_has_errors(db);
	}
	(void)df_ui_post(maint_check_done_ui, DF_PAYLOAD(res)); /* plain data: undelivered only with the window gone */
}

void df_index_maintenance_invoke(const df_view_state* s)
{
	maint_state.s = s;
	maint_state.active = true;
	maint_state.gen = df_cancel_begin(&maint_state.cancel);

	(void)df_dialog_status_show(DF_ICON_STAR, df_tt(DF_T_INDEX_MAINTENANCE_TITLE), true, on_maint_check_cancel, NULL);
	if (df_async_post(DF_QUEUE_DATABASE, maint_check_worker, DF_PAYLOAD(maint_state.gen)) != DD_OK)
	{
		maint_state.active = false;
		df_dialog_status_close();
	}
}

/* ---- Share / Email dialog ------------------------------------------------------------------------------------ */

typedef struct df_share_form_data
{
	uint8_t zip;
	uint8_t convert;
	uint8_t limit;
	int32_t max_side;
} df_share_form_data;

enum
{
	ID_SHARE_BODY = 1,
	ID_SHARE_ZIP,
	ID_SHARE_CONVERT,
	ID_SHARE_LIMIT,
	ID_SHARE_MAX_SIDE,
	ID_SHARE_WARNING,
	ID_SHARE_OK,
	ID_SHARE_CANCEL,
	ID_SHARE_CLOSE
};

typedef struct df_share_dialog_block
{
	ui_view view;
	ui_box_state root;
	ui_label_state title;
	char title_buf[DF_LINE_CAP];
	ui_box_state sep[2];
	ui_label_state body;
	char body_buf[DF_MESSAGE_CAP];
	ui_check_state zip_check;
	char zip_buf[DF_LINE_CAP];
	ui_check_state convert_check;
	ui_check_state limit_check;
	ui_number_state max_side_num;
	ui_label_state warning_label;
	char warning_buf[DF_LINE_CAP];
	ui_button_state ok_btn;
	char ok_buf[64];
	ui_button_state cancel_btn;
	ui_button_state close_btn;
} df_share_dialog_block;

static const ui_def df_share_def[] = {
	{.kind = UI_DOCK,
     .children = 2,
     .pad = 16,
     .gap = DF_GAP_GROUP,
     .flags = UI_CAPTION,
     .state = offsetof(df_share_dialog_block, root)},
	DF_DIALOG_CONTENT(8, DF_GAP_GROUP),
	{.kind = UI_LABEL,
     .id = ID_SHARE_BODY,
     .state = offsetof(df_share_dialog_block, body),
     .buffer = offsetof(df_share_dialog_block, body_buf),
     .capacity = sizeof(((df_share_dialog_block*)0)->body_buf),
     .flags = UI_WRAP},
	{.kind = UI_SEPARATOR, .state = (uint32_t)offsetof(df_share_dialog_block, sep[0])},
	{.kind = UI_CHECK,
     .id = ID_SHARE_ZIP,
     .state = offsetof(df_share_dialog_block, zip_check),
     .buffer = offsetof(df_share_dialog_block, zip_buf),
     .capacity = sizeof(((df_share_dialog_block*)0)->zip_buf)},
	{.kind = UI_CHECK,
     .id = ID_SHARE_CONVERT,
     .label = DF_T_EMAIL_CONVERT_TO_JPEG,
     .state = offsetof(df_share_dialog_block, convert_check)},
	{.kind = UI_ROW, .children = 2, .gap = 6, .align = UI_ALIGN_CENTRE},
	{.kind = UI_CHECK,
     .id = ID_SHARE_LIMIT,
     .grow = 1,
     .label = DF_T_EMAIL_LIMIT_DIMENSIONS,
     .state = offsetof(df_share_dialog_block, limit_check)},
	{.kind = UI_NUMBER,
     .id = ID_SHARE_MAX_SIDE,
     .width = 80,
     .state = offsetof(df_share_dialog_block, max_side_num),
     .min = 1.0,
     .max = 32768.0,
     .step = 100.0},
	{.kind = UI_LABEL,
     .id = ID_SHARE_WARNING,
     .state = offsetof(df_share_dialog_block, warning_label),
     .buffer = offsetof(df_share_dialog_block, warning_buf),
     .capacity = sizeof(((df_share_dialog_block*)0)->warning_buf),
     .flags = UI_WRAP},
	{.kind = UI_SEPARATOR, .state = (uint32_t)offsetof(df_share_dialog_block, sep[1])},
	{.kind = UI_ROW, .children = 3, .gap = 8},
	{.kind = UI_SPACER, .grow = 1},
	{.kind = UI_BUTTON,
     .id = ID_SHARE_OK,
     .state = offsetof(df_share_dialog_block, ok_btn),
     .buffer = offsetof(df_share_dialog_block, ok_buf),
     .capacity = sizeof(((df_share_dialog_block*)0)->ok_buf),
     .flags = UI_PRIMARY},
	{.kind = UI_BUTTON,
     .id = ID_SHARE_CANCEL,
     .label = DF_T_BUTTON_CANCEL,
     .state = offsetof(df_share_dialog_block, cancel_btn),
     .flags = UI_CANCEL},
	{.kind = UI_ROW, .children = 2, .dock = UI_TOP, .gap = 10, .align = UI_ALIGN_CENTRE},
	{.kind = UI_LABEL,
     .grow = 1,
     .style = UI_TEXT_HEADING,
     .state = offsetof(df_share_dialog_block, title),
     .buffer = offsetof(df_share_dialog_block, title_buf),
     .capacity = sizeof(((df_share_dialog_block*)0)->title_buf),
     .flags = UI_WRAP},
	DF_DIALOG_CLOSE(df_share_dialog_block, close_btn, ID_SHARE_CLOSE, UI_NO_FOCUS),
};

typedef struct df_share_state
{
	df_view_state* s;
	bool use_sheet;
	df_icon icon;
	dd_string title;
	df_share_form_data form;
	df_share_dialog_block block;
	bool accepted;
	char validation_error[DF_LINE_CAP];
	df_cancel cancel;
	bool active;
	df_outgoing_options outgoing;
} df_share_state;

static df_share_state share_state;

/* One preparation: its worker owns it until share_prepare_done_ui takes it back, so a cancelled job finishing late
   never touches the next one's files. */
typedef struct df_share_job
{
	uint32_t gen;
	bool use_sheet;
	df_icon icon;
	dd_string title;
	df_outgoing_options outgoing;
	df_array source_paths; /* dd_string (interned) */
	df_outgoing_files prepared;
} df_share_job;

static void share_job_free(df_share_job* job)
{
	df_outgoing_files_free(&job->prepared);
	df_array_free(&job->source_paths);
	dd_free(df_alloc(), job, sizeof *job);
}

static dd_string share_failed_text(bool use_sheet)
{
	return df_tt(use_sheet ? DF_T_SHARE_FAILED : DF_T_EMAIL_FAILED);
}

static dd_string share_sheet_title(dd_view_string paths, dd_slice_u8 out)
{
	if (paths.len == 1)
	{
		return df_text_copy(out, paths.p[0]);
	}
	return df_format_plural(DF_P_TITLE_ITEM_COUNT_FMT, (int64_t)paths.len, 0, out);
}

static void share_cleanup_worker(dd_view_u8 payload)
{
	(void)payload;
	char staging_buf[DF_PATH_CAP];
	df_clear_outgoing_staging(df_outgoing_staging_folder(dd_slice_of(staging_buf, sizeof staging_buf)));
}

static void share_job_release(void* block)
{
	share_job_free((df_share_job*)block);
}

static void share_mapi_hop2(void* block)
{
	df_share_job* job = (df_share_job*)block;
	const dd_view_string paths = {(const dd_string*)job->prepared.paths.p, job->prepared.paths.count};
	const df_mail_result mr = df_send_mail(paths);
	df_dialog_status_close();

	if (mr == DF_MAIL_CANCELED)
	{
		(void)df_dialog_message(job->icon, job->title, df_tt(DF_T_EMAIL_CANCELED), NULL, NULL);
	}
	else if (mr == DF_MAIL_FAILED)
	{
		(void)df_dialog_message(DF_ICON_ERROR, job->title, df_tt(DF_T_EMAIL_FAILED), NULL, NULL);
	}

	if (df_outgoing_options_writes_copies(&job->outgoing))
	{
		/* Unchecked: if the queue refuses it, the next share clears the staged copies first. */
		(void)df_async_post(DF_QUEUE_WORK, share_cleanup_worker, (dd_view_u8){NULL, 0});
	}
	share_job_release(job);
}

static void share_prepare_done_ui(void* block)
{
	df_share_job* job = (df_share_job*)block;

	if (!share_state.active || df_cancelled(&share_state.cancel, job->gen))
	{
		share_job_release(job);
		return;
	}

	share_state.active = false;

	if (!job->prepared.success)
	{
		df_dialog_status_close();
		const dd_string err_text = df_text_of(dd_view_of(job->prepared.error, sizeof job->prepared.error));
		const dd_string message = err_text.len > 0 ? err_text : share_failed_text(job->use_sheet);
		(void)df_dialog_message(DF_ICON_ERROR, job->title, message, NULL, NULL);
		share_job_release(job);
		return;
	}

	if (!job->use_sheet)
	{
		df_dialog_status_update(df_tt(DF_T_EMAIL_SENDING), 0, (int64_t)job->source_paths.count);
		const dd_string title = job->title;
		if (df_ui_post_owned(share_mapi_hop2, job, share_job_release) != DD_OK)
		{
			df_dialog_status_close();
			(void)df_dialog_message(DF_ICON_ERROR, title, df_tt(DF_T_EMAIL_FAILED), NULL, NULL);
		}
		return;
	}

	df_dialog_status_close();
	const dd_view_string paths = {(const dd_string*)job->prepared.paths.p, job->prepared.paths.count};
	char title_buf[DF_LINE_CAP];
	const dd_string stitle = share_sheet_title(paths, dd_slice_of(title_buf, sizeof title_buf));
	if (!df_share_files(paths, stitle))
	{
		(void)df_dialog_message(DF_ICON_ERROR, job->title, df_tt(DF_T_SHARE_FAILED), NULL, NULL);
	}
	share_job_release(job);
}

static bool sink_is_canceled(void* ctx)
{
	const df_share_job* job = (const df_share_job*)ctx;
	return df_cancelled(&share_state.cancel, job->gen);
}

static void sink_noop_str(void* ctx, dd_string s)
{
	(void)ctx;
	(void)s;
}

static void sink_noop_end(void* ctx, dd_string s, df_item_status st)
{
	(void)ctx;
	(void)s;
	(void)st;
}

static void sink_noop_msg(void* ctx, dd_string m, int64_t pos, int64_t total)
{
	(void)ctx;
	(void)m;
	(void)pos;
	(void)total;
}

static void share_prepare_worker(void* block)
{
	df_share_job* job = (df_share_job*)block;

	const df_status_sink sink = {
		.ctx = job,
		.start_item = sink_noop_str,
		.end_item = sink_noop_end,
		.abort = sink_noop_str,
		.complete = sink_noop_str,
		.message = sink_noop_msg,
		.show_message = sink_noop_str,
		.is_canceled = sink_is_canceled,
	};

	const dd_view_string sources = {(const dd_string*)job->source_paths.p, job->source_paths.count};
	char staging_buf[DF_PATH_CAP];
	const dd_string staging = df_outgoing_staging_folder(dd_slice_of(staging_buf, sizeof staging_buf));
	df_prepare_outgoing_files(sources, &job->outgoing, staging, &sink, &job->prepared);
	if (df_cancelled(&share_state.cancel, job->gen))
	{
		job->prepared.success = false;
	}

	/* Refused, the job is released: the preparing status stays up, as no result comes. */
	(void)df_ui_post_owned(share_prepare_done_ui, job, share_job_release);
}

static void on_share_cancel(void* ctx, uint32_t button)
{
	(void)ctx;
	(void)button;
	share_state.active = false;
	(void)df_cancel_begin(&share_state.cancel);
}

static void show_share_options_dialog(void);

static void on_share_options_button(void* ctx, uint32_t button)
{
	(void)ctx;
	if (button != DF_DIALOG_OK)
	{
		return;
	}

	if (share_state.form.limit != 0 && share_state.form.max_side < 1)
	{
		df_text_copy(dd_slice_of(share_state.validation_error, sizeof share_state.validation_error),
		             df_tt(DF_T_DIMENSION_MUST_BE_POSITIVE));
		show_share_options_dialog();
		return;
	}

	if (share_state.use_sheet)
	{
		df_setting()->share.zip = (share_state.form.zip != 0);
		df_setting()->share.convert = (share_state.form.convert != 0);
		df_setting()->share.limit = (share_state.form.limit != 0);
		df_setting()->share.max_side = share_state.form.max_side;
	}
	else
	{
		df_setting()->email.zip = (share_state.form.zip != 0);
		df_setting()->email.convert = (share_state.form.convert != 0);
		df_setting()->email.limit = (share_state.form.limit != 0);
		df_setting()->email.max_side = share_state.form.max_side;
	}

	share_state.outgoing.zip = (share_state.form.zip != 0);
	share_state.outgoing.convert_to_jpeg = (share_state.form.convert != 0);
	share_state.outgoing.max_side = share_state.form.limit != 0 ? share_state.form.max_side : 0;

	if (!share_state.use_sheet || df_outgoing_options_writes_copies(&share_state.outgoing))
	{
		df_share_job* const job = (df_share_job*)dd_alloc(df_alloc(), sizeof *job);
		if (job == NULL)
		{
			(void)df_dialog_message(DF_ICON_ERROR, share_state.title, share_failed_text(share_state.use_sheet), NULL,
			                        NULL);
			return;
		}
		memset(job, 0, sizeof *job);
		job->use_sheet = share_state.use_sheet;
		job->icon = share_state.icon;
		job->title = share_state.title;
		job->outgoing = share_state.outgoing;
		df_array_init(&job->source_paths, sizeof(dd_string));
		(void)df_item_set_file_paths(&share_state.s->selected, false, &job->source_paths);
		df_outgoing_files_init(&job->prepared);

		share_state.active = true;
		job->gen = df_cancel_begin(&share_state.cancel);
		(void)df_dialog_status_show(share_state.icon,
		                            df_tt(share_state.use_sheet ? DF_T_SHARE_PREPARING : DF_T_EMAIL_PREPARING), true,
		                            on_share_cancel, NULL);
		if (df_async_post_owned(DF_QUEUE_WORK, share_prepare_worker, job, share_job_release) != DD_OK)
		{
			share_state.active = false;
			df_dialog_status_close();
			(void)df_dialog_message(DF_ICON_ERROR, share_state.title, share_failed_text(share_state.use_sheet), NULL,
			                        NULL);
		}
	}
	else
	{
		df_array source_paths;
		df_array_init(&source_paths, sizeof(dd_string));
		(void)df_item_set_file_paths(&share_state.s->selected, false, &source_paths);
		const dd_view_string paths = {(const dd_string*)source_paths.p, source_paths.count};
		char title_buf[DF_LINE_CAP];
		const dd_string stitle = share_sheet_title(paths, dd_slice_of(title_buf, sizeof title_buf));
		if (!df_share_files(paths, stitle))
		{
			(void)df_dialog_message(DF_ICON_ERROR, share_state.title, df_tt(DF_T_SHARE_FAILED), NULL, NULL);
		}
		df_array_free(&source_paths);
	}
}

static uint32_t share_dialog_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)app;
	(void)reply;
	switch (e->type)
	{
	case UI_EV_OPENED:
		ui_enable(view, ID_SHARE_MAX_SIDE, share_state.form.limit != 0);
		ui_show(view, ID_SHARE_WARNING, share_state.validation_error[0] != 0);
		return UI_DONE;
	case UI_EV_TOGGLE:
		if (e->id == ID_SHARE_ZIP)
		{
			share_state.form.zip = e->in.value != 0 ? 1 : 0;
			return UI_DONE;
		}
		if (e->id == ID_SHARE_CONVERT)
		{
			share_state.form.convert = e->in.value != 0 ? 1 : 0;
			return UI_DONE;
		}
		if (e->id == ID_SHARE_LIMIT)
		{
			share_state.form.limit = e->in.value != 0 ? 1 : 0;
			ui_enable(view, ID_SHARE_MAX_SIDE, share_state.form.limit != 0);
			return UI_DONE;
		}
		return UI_DEFAULT;
	case UI_EV_CHANGE:
	case UI_EV_COMMIT:
		if (e->id == ID_SHARE_MAX_SIDE)
		{
			share_state.form.max_side = (int32_t)e->in.number;
			return UI_DONE;
		}
		return UI_DEFAULT;
	case UI_EV_PRESS:
		if (e->id == ID_SHARE_OK)
		{
			if (share_state.form.limit != 0 && share_state.form.max_side < 1)
			{
				const dd_string msg = df_tt(DF_T_DIMENSION_MUST_BE_POSITIVE);
				(void)df_text_copy(dd_slice_of(share_state.validation_error, sizeof share_state.validation_error), msg);
				(void)df_text_copy(dd_slice_of(share_state.block.warning_buf, sizeof share_state.block.warning_buf),
				                   msg);
				ui_show(view, ID_SHARE_WARNING, true);
				ui_update(view, ID_SHARE_WARNING);
				return UI_DONE;
			}
			share_state.accepted = true;
			ui_view_close(view);
			return UI_DONE;
		}
		if (e->id == ID_SHARE_CANCEL || e->id == ID_SHARE_CLOSE)
		{
			share_state.accepted = false;
			ui_view_close(view);
			return UI_DONE;
		}
		return UI_DEFAULT;
	case UI_EV_CLOSED:
		df_dialog_untrack(view);
		if (share_state.accepted)
		{
			share_state.accepted = false;
			on_share_options_button(NULL, DF_DIALOG_OK);
		}
		return UI_DONE;
	default: return UI_DEFAULT;
	}
}

static void show_share_options_dialog(void)
{
	ui_window* const w = df_frame_window();
	if (w == NULL)
	{
		return;
	}

	char info_buf[DF_LINE_CAP];
	const int64_t sel_count = (int64_t)df_item_set_count(&share_state.s->selected);
	const dd_string info = df_format_plural(share_state.use_sheet ? DF_P_SHARE_INFO_FMT : DF_P_EMAIL_INFO_FMT,
	                                        sel_count, 0, dd_slice_of(info_buf, sizeof info_buf));
	memset(&share_state.block, 0, sizeof share_state.block);
	share_state.block.view.def = df_share_def;
	share_state.block.view.count = (uint32_t)(sizeof df_share_def / sizeof df_share_def[0]);
	share_state.block.view.size = (uint32_t)sizeof share_state.block;
	share_state.block.view.name = df_cs("share");
	share_state.accepted = false;
	(void)df_text_copy(dd_slice_of(share_state.block.title_buf, sizeof share_state.block.title_buf), share_state.title);

	dd_slice_u8 body = dd_slice_of(share_state.block.body_buf, sizeof share_state.block.body_buf);
	share_state.block.body_buf[0] = 0;
	(void)df_text_append(body, info);
	(void)df_text_append(body, df_cs("\n\n"));
	(void)df_text_append(body, df_tt(share_state.use_sheet ? DF_T_SHARE_SMALL_HELP : DF_T_EMAIL_SMALL_HELP));

	(void)df_text_copy(dd_slice_of(share_state.block.zip_buf, sizeof share_state.block.zip_buf),
	                   df_tt(share_state.use_sheet ? DF_T_SHARE_ZIP : DF_T_EMAIL_ZIP));
	(void)df_text_copy(dd_slice_of(share_state.block.ok_buf, sizeof share_state.block.ok_buf),
	                   df_tt(share_state.use_sheet ? DF_T_BUTTON_SHARE : DF_T_BUTTON_SEND));
	share_state.block.zip_check.value = share_state.form.zip != 0 ? UI_CHECK_ON : UI_CHECK_OFF;
	share_state.block.convert_check.value = share_state.form.convert != 0 ? UI_CHECK_ON : UI_CHECK_OFF;
	share_state.block.limit_check.value = share_state.form.limit != 0 ? UI_CHECK_ON : UI_CHECK_OFF;
	share_state.block.max_side_num.value = (double)share_state.form.max_side;
	if (share_state.validation_error[0] != 0)
	{
		(void)df_text_copy(dd_slice_of(share_state.block.warning_buf, sizeof share_state.block.warning_buf),
		                   df_text_of(dd_view_of(share_state.validation_error, sizeof share_state.validation_error)));
	}

	const ui_dialog_desc desc = {
		.title = share_state.title,
		.size = {460.0f, 0.0f},
		.flags = UI_DIALOG_MODAL | UI_DIALOG_DRAWN_CAPTION,
	};
	if (ui_dialog_show(w, &share_state.block.view, share_dialog_fn, NULL, &desc) == DD_OK)
	{
		df_dialog_track(&share_state.block.view, false);
		ui_update_view(&share_state.block.view);
		(void)ui_focus(&share_state.block.view, ID_SHARE_OK);
	}
}

void df_share_invoke(df_view_state* s)
{
	if (s == NULL)
	{
		return;
	}

	df_view_state_pause(s);

	const bool use_sheet = df_platform_can_share_files();
	const dd_string title = df_tt(use_sheet ? DF_T_COMMAND_SHARE : DF_T_COMMAND_SHARE_EMAIL);
	const df_icon icon = use_sheet ? DF_ICON_SHARE : DF_ICON_MAIL;

	if (!df_can_process_selection_or_explain(s, title, DF_PROCESS_LOCAL_FILE))
	{
		return;
	}

	share_state.s = s;
	share_state.use_sheet = use_sheet;
	share_state.title = title;
	share_state.icon = icon;
	share_state.validation_error[0] = 0;

	if (use_sheet)
	{
		share_state.form.zip = df_setting()->share.zip ? 1 : 0;
		share_state.form.convert = df_setting()->share.convert ? 1 : 0;
		share_state.form.limit = df_setting()->share.limit ? 1 : 0;
		share_state.form.max_side = df_setting()->share.max_side;
	}
	else
	{
		share_state.form.zip = df_setting()->email.zip ? 1 : 0;
		share_state.form.convert = df_setting()->email.convert ? 1 : 0;
		share_state.form.limit = df_setting()->email.limit ? 1 : 0;
		share_state.form.max_side = df_setting()->email.max_side;
	}

	show_share_options_dialog();
}

/* ---- Scan invoke --------------------------------------------------------------------------------------------- */

static void show_scan_failure(const char* error_message)
{
	char msg[DF_MESSAGE_TEXT_CAP];
	snprintf(msg, sizeof msg, "%.*s\n%s", (int)df_tt(DF_T_SCAN_FAILED).len, (const char*)df_tt(DF_T_SCAN_FAILED).p,
	         error_message);
	(void)df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_COMMAND_SCAN), df_cs(msg), NULL, NULL);
}

void df_scan_invoke(df_view_state* s)
{
	if (s == NULL)
	{
		return;
	}

	uint8_t save_buf[DF_PATH_CAP];
	const dd_string save_path = df_view_state_save_path(s, dd_slice_of(save_buf, sizeof save_buf));
	const df_scan_result sr = df_scan(save_path);

	if (sr.success)
	{
		const dd_string saved = df_cs(sr.saved_file_path);
		const dd_view_string selection = {&saved, 1};
		(void)df_view_state_open(s, &s->search, selection);
	}
	else
	{
		show_scan_failure(sr.error_message);
	}
}

/* ---- Capture invoke ------------------------------------------------------------------------------------------ */

typedef struct df_capture_ctx
{
	df_view_state* s;
	char source_path[DF_PATH_CAP];
	char save_path[DF_PATH_CAP];
	df_file_load_result loaded;
	bool has_loaded;
} df_capture_ctx;

static df_capture_ctx capture_state;

static const ui_form_field capture_form_fields[] = {
	{.type = UI_TYPE_CHARS, .at = offsetof(df_capture_ctx, save_path), .size = sizeof(((df_capture_ctx*)0)->save_path)},
};

static void on_capture_dialog(void* ctx, uint32_t button)
{
	(void)ctx;
	if (button == DF_DIALOG_OK && capture_state.has_loaded)
	{
		df_files ff;
		if (df_files_init(&ff) == DD_OK)
		{
			const dd_string dst = df_text_of(dd_view_of(capture_state.save_path, sizeof capture_state.save_path));
			if (!df_files_save(&ff, dst, &capture_state.loaded))
			{
				(void)df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_COMMAND_CAPTURE), df_tt(DF_T_ERROR_SAVE_IMAGE), NULL,
				                        NULL);
			}
			df_files_free(&ff);
		}
	}
	if (capture_state.has_loaded)
	{
		df_file_load_result_free(&capture_state.loaded);
		capture_state.has_loaded = false;
	}
}

static void on_capture_display(void* ctx, const df_file_load_result* lr)
{
	(void)ctx;
	if (lr == NULL || df_file_load_result_is_empty(lr))
	{
		return;
	}

	if (capture_state.has_loaded)
	{
		df_file_load_result_free(&capture_state.loaded);
		capture_state.has_loaded = false;
	}
	df_file_load_result_init(&capture_state.loaded);
	if (df_file_load_result_copy(&capture_state.loaded, lr) != DD_OK)
	{
		return;
	}
	capture_state.has_loaded = true;

	const dd_string save_ext = df_file_load_result_is_jpeg(lr) ? df_cs("jpg") : df_cs("png");
	uint8_t folder_buf[DF_PATH_CAP];
	const dd_string save_folder = df_view_state_save_path(capture_state.s, dd_slice_of(folder_buf, sizeof folder_buf));
	const dd_string src = df_text_of(dd_view_of(capture_state.source_path, sizeof capture_state.source_path));
	const dd_string save_name = df_path_stem(src);

	char name_buf[DF_PATH_CAP];
	snprintf(name_buf, sizeof name_buf, "%.*s.%.*s", (int)save_name.len, (const char*)save_name.p, (int)save_ext.len,
	         (const char*)save_ext.p);
	uint8_t cand_buf[DF_PATH_CAP];
	dd_string cand = df_path_combine(save_folder, df_cs(name_buf), dd_slice_of(cand_buf, sizeof cand_buf));

	int32_t idx = 1;
	sys_path_state st = {0};
	while (sys_path_state_get(cand, &st, NULL) == DD_OK && st.presence == SYS_PRESENCE_FOUND && idx < 1000)
	{
		snprintf(name_buf, sizeof name_buf, "%.*s-%" PRId32 ".%.*s", (int)save_name.len, (const char*)save_name.p, idx,
		         (int)save_ext.len, (const char*)save_ext.p);
		cand = df_path_combine(save_folder, df_cs(name_buf), dd_slice_of(cand_buf, sizeof cand_buf));
		++idx;
	}

	df_path_copy(dd_slice_of((uint8_t*)capture_state.save_path, sizeof capture_state.save_path), cand);

	const df_dialog_spec spec = {
		.title = df_tt(DF_T_COMMAND_CAPTURE),
		.icon = DF_ICON_CAMERA,
		.form_fields = capture_form_fields,
		.form_field_count = 1,
		.form_struct = &capture_state,
		.buttons = {DF_DIALOG_OK, DF_DIALOG_CANCEL, 0, 0},
		.default_button = DF_DIALOG_OK,
	};
	(void)df_dialog_show(&spec, on_capture_dialog, NULL);
}

void df_capture_invoke(df_view_state* s)
{
	if (s == NULL)
	{
		return;
	}
	const df_item* item = df_view_state_command_item(s);
	if (item == NULL)
	{
		return;
	}

	uint8_t pbuf[DF_PATH_CAP];
	const dd_string path = df_item_path(item, dd_slice_of(pbuf, sizeof pbuf));
	capture_state.s = s;
	df_path_copy(dd_slice_of((uint8_t*)capture_state.source_path, sizeof capture_state.source_path), path);
	df_view_state_capture_display(s, on_capture_display, NULL);
}

/* ---- Desktop background invoke ------------------------------------------------------------------------------- */

typedef struct df_wallpaper_ctx
{
	df_view_state* s;
	df_file_load_result loaded;
	const df_image* preview;
	bool has_loaded;
	uint8_t maximize_form;
	bool maximize_preview;
	char write_path[DF_PATH_CAP];
	char temp_path[DF_PATH_CAP];
	ld_size dimensions;
} df_wallpaper_ctx;

static df_wallpaper_ctx wallpaper_state;

typedef struct df_wallpaper_work_result
{
	bool ok;
	char write_path[DF_PATH_CAP];
	char error[DF_MESSAGE_CAP];
} df_wallpaper_work_result;

/* has_loaded holds from the capture until the dialog is cancelled or its worker reports back: the dialog draws the
   preview and the worker reads the loaded file, so nothing replaces either in between. */
static void wallpaper_release(void)
{
	if (wallpaper_state.preview != NULL)
	{
		df_image_release(wallpaper_state.preview);
		wallpaper_state.preview = NULL;
	}
	if (wallpaper_state.has_loaded)
	{
		df_file_load_result_free(&wallpaper_state.loaded);
		wallpaper_state.has_loaded = false;
	}
}

static void wallpaper_done_ui(dd_view_u8 payload)
{
	df_wallpaper_work_result* res = NULL;
	if (payload.len == sizeof res)
	{
		memcpy(&res, payload.p, sizeof res);
	}
	df_dialog_status_close();
	if (res != NULL)
	{
		if (res->ok)
		{
			df_set_desktop_wallpaper(df_cs(res->write_path));
		}
		else
		{
			(void)df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_COMMAND_DESKTOP_BACKGROUND), df_cs(res->error), NULL,
			                        NULL);
		}
		dd_free(df_alloc(), res, sizeof *res);
	}
	else
	{
		(void)df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_COMMAND_DESKTOP_BACKGROUND), df_tt(DF_T_ERROR_SAVE_IMAGE),
		                        NULL, NULL);
	}
	wallpaper_release();
}

/* A result the window closed before taking: only the block goes, as the discard may not touch UI state. */
static void wallpaper_done_discard(void* ctx, dd_view_u8 payload)
{
	(void)ctx;
	df_wallpaper_work_result* res = NULL;
	if (payload.len == sizeof res)
	{
		memcpy(&res, payload.p, sizeof res);
	}
	if (res != NULL)
	{
		dd_free(df_alloc(), res, sizeof *res);
	}
}

static void wallpaper_post_done(df_wallpaper_work_result* res)
{
	if (df_ui_post_with_discard(wallpaper_done_ui, DF_PAYLOAD(res), wallpaper_done_discard) != DD_OK && res != NULL)
	{
		dd_free(df_alloc(), res, sizeof *res);
	}
}

static void wallpaper_worker(dd_view_u8 payload)
{
	(void)payload;
	df_wallpaper_work_result* res = (df_wallpaper_work_result*)dd_alloc(df_alloc(), sizeof *res);
	if (res == NULL)
	{
		wallpaper_post_done(NULL);
		return;
	}
	memset(res, 0, sizeof *res);
	df_path_copy(dd_slice_of((uint8_t*)res->write_path, sizeof res->write_path), df_cs(wallpaper_state.write_path));

	df_files ff;
	if (df_files_init(&ff) != DD_OK)
	{
		res->ok = false;
		df_text_copy(dd_slice_of((uint8_t*)res->error, sizeof res->error), df_tt(DF_T_ERROR_SAVE_IMAGE));
		wallpaper_post_done(res);
		return;
	}

	const dd_string temp_p = df_cs(wallpaper_state.temp_path);
	const dd_string write_p = df_cs(wallpaper_state.write_path);
	if (!df_files_save(&ff, temp_p, &wallpaper_state.loaded))
	{
		res->ok = false;
		snprintf(res->error, sizeof res->error, "%s", wallpaper_state.temp_path);
	}
	else
	{
		df_image_edits edits;
		df_image_edits_init(&edits);
		edits.scale = wallpaper_state.dimensions;
		const df_file_encode_params params = df_file_encode_params_default();
		const df_file_update_result ur = df_files_update(&ff, temp_p, write_p, NULL, &edits, &params, false,
		                                                 df_string_empty(), df_string_empty(), NULL, NULL);
		if (ur.op.code != DF_FILE_OP_OK)
		{
			res->ok = false;
			df_text_copy(dd_slice_of((uint8_t*)res->error, sizeof res->error),
			             df_text_of(dd_view_of(ur.op.error_message, sizeof ur.op.error_message)));
		}
		else
		{
			res->ok = true;
		}
	}

	sys_path_state st = {0};
	if (sys_path_state_get(temp_p, &st, NULL) == DD_OK && st.presence == SYS_PRESENCE_FOUND)
	{
		(void)sys_path_delete(temp_p, NULL);
	}

	df_files_free(&ff);
	wallpaper_post_done(res);
}

static const ui_form_field wallpaper_form_fields[] = {
	{.label = DF_T_MAXIMIZE_IMAGE,
     .type = UI_TYPE_BOOL,
     .at = offsetof(df_wallpaper_ctx, maximize_form),
     .size = sizeof(((df_wallpaper_ctx*)0)->maximize_form)},
};

static void prepare_wallpaper_write_path(void)
{
	uint8_t app_data_buf[DF_PATH_CAP];
	dd_string app_data = df_string_empty();
	(void)pf_app_data_folder(dd_slice_of(app_data_buf, sizeof app_data_buf), &app_data);

	uint8_t write_buf[DF_PATH_CAP];
	const dd_string wp = df_path_combine(app_data, df_cs("wallpaper.png"), dd_slice_of(write_buf, sizeof write_buf));
	df_path_copy(dd_slice_of((uint8_t*)wallpaper_state.write_path, sizeof wallpaper_state.write_path), wp);
}

static void on_wallpaper_dialog(void* ctx, uint32_t button)
{
	(void)ctx;
	if (button != DF_DIALOG_OK || !wallpaper_state.has_loaded)
	{
		wallpaper_release();
		return;
	}

	const bool maximize = wallpaper_state.maximize_form != 0;
	df_setting()->desktop_background.maximize = maximize;

	prepare_wallpaper_write_path();

	uint8_t temp_buf[DF_PATH_CAP];
	dd_string temp_dir = df_string_empty();
	(void)sys_folder_path(SYS_FOLDER_TEMP, dd_slice_of(temp_buf, sizeof temp_buf), &temp_dir, NULL);
	uint8_t tp_buf[DF_PATH_CAP];
	const dd_string tp = df_path_combine(temp_dir, df_cs("df-wallpaper-tmp.png"), dd_slice_of(tp_buf, sizeof tp_buf));
	df_path_copy(dd_slice_of((uint8_t*)wallpaper_state.temp_path, sizeof wallpaper_state.temp_path), tp);

	ld_size screen_extent = {1920, 1080};
	pf_monitor mon;
	size_t mon_count = 0;
	if (pf_monitors((pf_monitor_slice){&mon, 1}, &mon_count) == DD_OK && mon_count > 0)
	{
		screen_extent.width = mon.bounds.right - mon.bounds.left;
		screen_extent.height = mon.bounds.bottom - mon.bounds.top;
	}
	const int32_t max_dim = df_max_i32(screen_extent.width, screen_extent.height);
	wallpaper_state.dimensions = maximize ? (ld_size){max_dim, max_dim} : screen_extent;

	(void)df_dialog_status_show(DF_ICON_WALLPAPER, df_tt(DF_T_COMMAND_DESKTOP_BACKGROUND), false, NULL, NULL);
	if (df_async_post(DF_QUEUE_WORK, wallpaper_worker, (dd_view_u8){NULL, 0}) != DD_OK)
	{
		df_dialog_status_close();
		wallpaper_release();
	}
}

static void on_wallpaper_captured(void* ctx, const df_file_load_result* lr)
{
	(void)ctx;
	if (lr == NULL || df_file_load_result_is_empty(lr) || wallpaper_state.has_loaded)
	{
		return;
	}

	wallpaper_release();
	df_file_load_result_init(&wallpaper_state.loaded);
	if (df_file_load_result_copy(&wallpaper_state.loaded, lr) != DD_OK)
	{
		return;
	}
	wallpaper_state.has_loaded = true;
	wallpaper_state.maximize_preview = df_setting()->desktop_background.maximize;
	wallpaper_state.maximize_form = wallpaper_state.maximize_preview ? 1 : 0;
	wallpaper_state.preview = df_file_load_result_to_surface(&wallpaper_state.loaded, (ld_size){640, 360}, false, NULL,
	                                                         0, DF_DECODE_INTENT_THUMBNAIL);

	const df_dialog_extra_row extra = {
		.kind = DF_DIALOG_EXTRA_WALLPAPER,
		.data.wallpaper = {.image = wallpaper_state.preview, .maximize = &wallpaper_state.maximize_preview},
	};
	const df_dialog_spec spec = {
		.title = df_tt(DF_T_COMMAND_DESKTOP_BACKGROUND),
		.icon = DF_ICON_WALLPAPER,
		.text = df_tt(DF_T_DESKTOP_BACKGROUND_INFO),
		.form_fields = wallpaper_form_fields,
		.form_field_count = 1,
		.form_struct = &wallpaper_state,
		.buttons = {DF_DIALOG_OK, DF_DIALOG_CANCEL, 0, 0},
		.default_button = DF_DIALOG_OK,
	};
	if (df_dialog_show_ex(&spec, (df_dialog_extra_list){&extra, 1}, on_wallpaper_dialog, NULL) != DD_OK)
	{
		wallpaper_release();
	}
}

void df_desktop_background_invoke(df_view_state* s)
{
	if (s == NULL)
	{
		return;
	}
	wallpaper_state.s = s;
	df_view_state_capture_display(s, on_wallpaper_captured, NULL);
}

/* ---- Eject invoke -------------------------------------------------------------------------------------------- */

typedef struct df_eject_drive
{
	char name[DF_SHORT_TEXT_CAP];
	char title[DF_LINE_CAP];
	char details[DF_MESSAGE_CAP];
} df_eject_drive;

typedef struct df_eject_ctx
{
	df_eject_drive drives[16];
	size_t count;
	int32_t selected;
	bool ejecting;
} df_eject_ctx;

static df_eject_ctx eject_state;

typedef struct df_eject_op_result
{
	bool ok;
	dd_string name; /* interned */
} df_eject_op_result;

static void eject_op_done_ui(dd_view_u8 payload)
{
	df_eject_op_result res = {0};
	if (payload.len == sizeof res)
	{
		memcpy(&res, payload.p, sizeof res);
	}
	eject_state.ejecting = false;
	df_dialog_status_close();
	df_frame_invalidate_view(DF_VIEW_INVALID_SIDEBAR_DRIVES);

	if (!res.ok)
	{
		char msg[DF_MESSAGE_CAP];
		const dd_string fmt = df_tt(DF_T_EJECT_FAILED_FMT);
		snprintf(msg, sizeof msg, "%.*s (%.*s)", (int)fmt.len, (const char*)fmt.p, (int)res.name.len,
		         (const char*)res.name.p);
		(void)df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_COMMAND_EJECT), df_cs(msg), NULL, NULL);
	}
}

static void eject_op_worker(dd_view_u8 payload)
{
	df_eject_op_result res = {0};
	if (payload.len == sizeof res.name)
	{
		memcpy(&res.name, payload.p, sizeof res.name);
	}
	res.ok = res.name.len > 0 && df_platform_eject(res.name);
	(void)df_ui_post(eject_op_done_ui, DF_PAYLOAD(res)); /* plain data: undelivered only with the window gone */
}

static void on_eject_dialog(void* ctx, uint32_t button)
{
	(void)ctx;
	if (button != DF_DIALOG_OK || eject_state.count == 0 || eject_state.ejecting)
	{
		return;
	}
	const size_t idx = (size_t)eject_state.selected;
	if (idx >= eject_state.count)
	{
		return;
	}
	const dd_string name = df_intern(df_cs(eject_state.drives[idx].name));
	if (name.len == 0)
	{
		return;
	}
	eject_state.ejecting = true;
	(void)df_dialog_status_show(DF_ICON_EJECT, df_tt(DF_T_COMMAND_EJECT), false, NULL, NULL);
	if (df_async_post(DF_QUEUE_WORK, eject_op_worker, DF_PAYLOAD(name)) != DD_OK)
	{
		eject_state.ejecting = false;
		df_dialog_status_close();
	}
}

static void eject_scan_done_ui(dd_view_u8 payload)
{
	const dd_block* drives_block = NULL;
	if (payload.len == sizeof drives_block)
	{
		memcpy(&drives_block, payload.p, sizeof drives_block);
	}

	eject_state.count = 0;
	eject_state.selected = 0;

	if (drives_block != NULL)
	{
		size_t count = 0;
		const sys_drive* entries = sys_drives_entries(drives_block, &count);
		for (size_t i = 0; i < count && eject_state.count < 16; ++i)
		{
			if (entries[i].type != SYS_DRIVE_REMOVABLE)
			{
				continue;
			}
			df_eject_drive* dst = &eject_state.drives[eject_state.count++];
			memset(dst, 0, sizeof *dst);
			const dd_string name = dd_block_string(drives_block, entries[i].name);
			const dd_string vol = dd_block_string(drives_block, entries[i].vol_name);
			const dd_string fs = dd_block_string(drives_block, entries[i].file_system);
			df_text_copy(dd_slice_of((uint8_t*)dst->name, sizeof dst->name), name);
			snprintf(dst->title, sizeof dst->title, "%.*s", (int)name.len, (const char*)name.p);
			snprintf(dst->details, sizeof dst->details, "%.*s%s%.*s", (int)vol.len, (const char*)vol.p,
			         (vol.len > 0 && fs.len > 0) ? ", " : "", (int)fs.len, (const char*)fs.p);
		}
		dd_block_free(drives_block, df_alloc());
	}

	if (eject_state.count == 0)
	{
		(void)df_dialog_message(DF_ICON_EJECT, df_tt(DF_T_COMMAND_EJECT), df_tt(DF_T_EJECT_NONE_FOUND), NULL, NULL);
		return;
	}

	char body[DF_MESSAGE_CAP];
	dd_slice_u8 bslice = dd_slice_of((uint8_t*)body, sizeof body);
	body[0] = 0;
	df_text_append(bslice, df_tt(DF_T_EJECT_HELP));
	for (size_t i = 0; i < eject_state.count; ++i)
	{
		df_text_append(bslice, df_cs("\n- "));
		df_text_append(bslice, df_cs(eject_state.drives[i].title));
		if (eject_state.drives[i].details[0] != 0)
		{
			df_text_append(bslice, df_cs(" ("));
			df_text_append(bslice, df_cs(eject_state.drives[i].details));
			df_text_append(bslice, df_cs(")"));
		}
	}

	const df_dialog_spec spec = {
		.title = df_tt(DF_T_COMMAND_EJECT),
		.icon = DF_ICON_EJECT,
		.text = df_cs(body),
		.buttons = {DF_DIALOG_OK, DF_DIALOG_CANCEL, 0, 0},
		.button_text = {df_tt(DF_T_COMMAND_EJECT), df_tt(DF_T_BUTTON_CANCEL)},
		.default_button = DF_DIALOG_OK,
	};
	(void)df_dialog_show(&spec, on_eject_dialog, NULL);
}

/* A scan the window closed before taking: its drives go back. */
static void eject_scan_done_discard(void* ctx, dd_view_u8 payload)
{
	(void)ctx;
	const dd_block* drives_block = NULL;
	if (payload.len == sizeof drives_block)
	{
		memcpy(&drives_block, payload.p, sizeof drives_block);
	}
	if (drives_block != NULL)
	{
		dd_block_free(drives_block, df_alloc());
	}
}

static void eject_scan_worker(dd_view_u8 payload)
{
	(void)payload;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 1024);
	dd_pack pack = {0};
	pack.alloc = df_alloc();
	const dd_block* drives_block = NULL;
	if (sys_drives_scan(&scratch, &pack, &drives_block, NULL) != DD_OK)
	{
		drives_block = NULL;
	}
	dd_arena_free(&scratch);
	if (df_ui_post_with_discard(eject_scan_done_ui, DF_PAYLOAD(drives_block), eject_scan_done_discard) != DD_OK &&
	    drives_block != NULL)
	{
		dd_block_free(drives_block, df_alloc());
	}
}

void df_eject_invoke(df_view_state* s)
{
	(void)s;
	if (!df_platform_can_eject())
	{
		return;
	}
	/* Unchecked: nothing is shown or held until the scan reports, so a refused post just does nothing. */
	(void)df_async_post(DF_QUEUE_WORK, eject_scan_worker, (dd_view_u8){NULL, 0});
}

/* ---- Stepping a dialog's list from its edit ------------------------------------------------------------------ */

/* How far Up, Down, Page Up or Page Down, pressed in a dialog's edit, steps the list under it; 0 for any other key,
   a key let go, or one held with a modifier. The edit passes these on while it shows no completions. */
static int32_t dlg_list_key_step(const ui_event* e)
{
	if (e->in.input.kind != (uint16_t)UI_IN_KEY_DOWN || (e->in.input.mods & UI_MOD_MASK) != 0)
	{
		return 0;
	}
	switch (e->in.input.key)
	{
	case UI_KEY_UP: return -1;
	case UI_KEY_DOWN: return 1;
	case UI_KEY_PAGE_UP: return -8;
	case UI_KEY_PAGE_DOWN: return 8;
	default: return 0;
	}
}

/* The row delta rows from at, held to the count rows there are (count > 0). */
static size_t dlg_step_row(size_t at, size_t count, int32_t delta)
{
	const size_t from = at < count ? at : count - 1u;
	if (delta < 0)
	{
		const size_t back = (size_t)(-(int64_t)delta);
		return from > back ? from - back : 0;
	}
	const size_t to = from + (size_t)delta;
	return to < count ? to : count - 1u;
}

/* ---- Copy / Move to folder dialog ---------------------------------------------------------------------------- */

/* Old Diffractor's folder picker: the selection's thumbnails, an edit over the folders that match it (the recent ones
   while it is empty), Browse, and whether to open the folder afterwards. Accepting queues the transfer, which asks
   before anything would be overwritten. */

enum
{
	CM_MAX_ROWS = 12,
	CHOOSER_MAX_THUMBS = 3
};

static const float CM_THUMB_DIPS = 56.0f;
static const float CM_THUMB_GAP_DIPS = 6.0f;

enum
{
	CM_ID_ROOT = 1,
	CM_ID_TITLE = 3,
	CM_ID_MESSAGE,
	CM_ID_PREVIEWS,
	CM_ID_EDIT,
	CM_ID_BROWSE,
	CM_ID_LIST,
	CM_ID_STATUS,
	CM_ID_CHECK_OPEN,
	CM_ID_ACCEPT,
	CM_ID_CANCEL,
	CM_ID_CLOSE
};

/* Browse's answer comes back under "CPM1" and the dialog's session. */
#define CM_BROWSE_TAG 0x43504D31u

typedef struct cm_row
{
	uint64_t key; /* its index + 1 */
	char path[DF_PATH_CAP];
	char badge[32];
	uint32_t icon;
	uint8_t ui_state;
} cm_row;

typedef struct chooser_previews
{
	const df_image* thumbs[CHOOSER_MAX_THUMBS];
	draw_texture_ref textures[CHOOSER_MAX_THUMBS];
	size_t count;
} chooser_previews;

typedef struct cm_block
{
	ui_view view;
	ui_box_state root;
	ui_label_state title_label;
	char title_buf[DF_LINE_CAP];
	ui_label_state message_label;
	char message_buf[DF_MESSAGE_CAP];
	ui_canvas_state previews;
	ui_separator_state sep;
	ui_edit_state edit;
	char edit_buf[DF_PATH_CAP];
	char edit_undo[DF_PATH_CAP];
	ui_button_state browse;
	ui_list_state list;
	ui_label_state status_label;
	char status_buf[DF_MESSAGE_CAP];
	ui_check_state open_check;
	ui_button_state accept_btn;
	char accept_buf[DF_LINE_CAP];
	ui_button_state cancel_btn;
	ui_button_state close_btn;
} cm_block;

/* The dialog's, on the UI thread. The block is ui's from the show until UI_EV_CLOSED. */
static struct
{
	bool open;
	bool is_move;
	bool waiting;           /* a search is out, and its results are wanted */
	bool accept_when_ready; /* accept was asked while waiting: it runs when they come */
	bool accepted;
	uint32_t session;
	df_view_state* s;
	df_destination_completer* completer;
	df_array results; /* df_match_candidate, the completer's */
	cm_row rows[CM_MAX_ROWS];
	size_t row_count;
	size_t selected;
	uint32_t rows_gen;
	chooser_previews previews;
	cm_block block;
} cm;

static const ui_field cm_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(cm_row, key)},
	{.use = UI_USE_TITLE, .type = UI_TYPE_CHARS, .at = offsetof(cm_row, path), .size = sizeof(((cm_row*)0)->path)},
	{.use = UI_USE_ICON, .type = UI_TYPE_U32, .at = offsetof(cm_row, icon)},
	{.use = UI_USE_COLUMN,
     .type = UI_TYPE_CHARS,
     .at = offsetof(cm_row, badge),
     .size = sizeof(((cm_row*)0)->badge),
     .flags = UI_FIELD_RIGHT},
	{.use = UI_USE_STATE, .type = UI_TYPE_U8, .at = offsetof(cm_row, ui_state)},
};

static const ui_def cm_def[] = {
	{.kind = UI_COLUMN,
     .id = CM_ID_ROOT,
     .children = 7,
     .pad = 16,
     .gap = DF_GAP_GROUP,
     .flags = UI_CAPTION,
     .state = offsetof(cm_block, root)},
	{.kind = UI_ROW, .children = 2},
	{.kind = UI_LABEL,
     .id = CM_ID_TITLE,
     .grow = 1,
     .style = UI_TEXT_HEADING,
     .state = offsetof(cm_block, title_label),
     .buffer = offsetof(cm_block, title_buf),
     .capacity = sizeof(((cm_block*)0)->title_buf)},
	{.kind = UI_BUTTON,
     .id = CM_ID_CLOSE,
     .icon = DF_ICON_CLOSE,
     .label = DF_T_BUTTON_CLOSE,
     .width = 32,
     .height = 32,
     .style = UI_BUTTON_ICON,
     .flags = UI_NO_FOCUS | UI_BUTTON_ICON_ONLY,
     .state = offsetof(cm_block, close_btn)},
	{.kind = UI_ROW, .children = 2, .gap = 12},
	{.kind = UI_CANVAS, .id = CM_ID_PREVIEWS, .width = 180, .height = 68, .state = offsetof(cm_block, previews)},
	{.kind = UI_LABEL,
     .id = CM_ID_MESSAGE,
     .grow = 1,
     .flags = UI_WRAP,
     .state = offsetof(cm_block, message_label),
     .buffer = offsetof(cm_block, message_buf),
     .capacity = sizeof(((cm_block*)0)->message_buf)},
	{.kind = UI_ROW, .children = 2, .gap = 8},
	{.kind = UI_EDIT,
     .id = CM_ID_EDIT,
     .style = UI_EDIT_SEARCH,
     .label = DF_T_SEARCH_DESTINATIONS,
     .grow = 1,
     .flags = UI_FOCUSABLE,
     .state = offsetof(cm_block, edit),
     .buffer = offsetof(cm_block, edit_buf),
     .capacity = sizeof(((cm_block*)0)->edit_buf),
     .extra = offsetof(cm_block, edit_undo),
     .extra_capacity = sizeof(((cm_block*)0)->edit_undo)},
	{.kind = UI_BUTTON,
     .id = CM_ID_BROWSE,
     .style = UI_BUTTON_ICON,
     .width = 32,
     .icon = DF_ICON_FOLDER,
     .label = DF_T_BROWSE_FOR_FOLDER,
     .flags = UI_FOCUSABLE | UI_TOOLTIP | UI_BUTTON_ICON_ONLY,
     .state = offsetof(cm_block, browse)},
	{.kind = UI_LIST,
     .id = CM_ID_LIST,
     .height = 300,
     .grow = 1,
     .flags = UI_FOCUSABLE | UI_BORDER,
     .state = offsetof(cm_block, list)},
	{.kind = UI_LABEL,
     .id = CM_ID_STATUS,
     .flags = UI_WRAP,
     .state = offsetof(cm_block, status_label),
     .buffer = offsetof(cm_block, status_buf),
     .capacity = sizeof(((cm_block*)0)->status_buf)},
	{.kind = UI_SEPARATOR, .state = offsetof(cm_block, sep)},
	{.kind = UI_ROW, .children = 3, .gap = 8},
	{.kind = UI_CHECK,
     .id = CM_ID_CHECK_OPEN,
     .grow = 1,
     .label = DF_T_OPEN_DEST,
     .flags = UI_FOCUSABLE,
     .state = offsetof(cm_block, open_check)},
	{.kind = UI_BUTTON,
     .id = CM_ID_ACCEPT,
     .min_width = 88,
     .flags = UI_FOCUSABLE | UI_PRIMARY,
     .state = offsetof(cm_block, accept_btn),
     .buffer = offsetof(cm_block, accept_buf),
     .capacity = sizeof(((cm_block*)0)->accept_buf)},
	{.kind = UI_BUTTON,
     .id = CM_ID_CANCEL,
     .min_width = 88,
     .label = DF_T_BUTTON_CANCEL,
     .flags = UI_FOCUSABLE | UI_CANCEL,
     .state = offsetof(cm_block, cancel_btn)},
};

static void cm_show_status(dd_string text)
{
	(void)ui_set_text(&cm.block.view, CM_ID_STATUS, text);
	ui_show(&cm.block.view, CM_ID_STATUS, text.len > 0);
}

static void cm_bind_rows(void)
{
	const ui_binding binding = {
		.fields = cm_fields,
		.field_count = (uint32_t)(sizeof cm_fields / sizeof cm_fields[0]),
		.records = cm.rows,
		.count = (uint32_t)cm.row_count,
		.stride = sizeof cm.rows[0],
		.generation = cm.rows_gen,
	};
	const dd_status st = ui_bind(&cm.block.view, CM_ID_LIST, binding);
	if (st != DD_OK)
	{
		df_log(df_cs("copy or move binding"), dd_status_name(st));
	}
}

/* The rows from the completer's results, the first selected. recents: they are the recent folders. */
static void cm_build_rows(bool recents)
{
	cm.row_count = 0;
	for (size_t i = 0; i < cm.results.count && cm.row_count < CM_MAX_ROWS; ++i)
	{
		const df_match_candidate* c = (const df_match_candidate*)df_array_at(&cm.results, i);
		const dd_string path = c->folder.len > 0 ? c->folder : c->text;
		if (path.len == 0)
		{
			continue;
		}
		cm_row* row = &cm.rows[cm.row_count];
		memset(row, 0, sizeof *row);
		row->key = (uint64_t)cm.row_count + 1u;
		(void)df_text_copy(dd_slice_of(row->path, sizeof row->path), path);
		if (recents)
		{
			(void)df_text_copy(dd_slice_of(row->badge, sizeof row->badge), df_tt(DF_T_RECENT));
		}
		row->icon = c->icon != 0 ? c->icon : DF_ICON_FOLDER;
		cm.row_count++;
	}
	cm.selected = 0;
	if (cm.row_count > 0)
	{
		cm.rows[0].ui_state = UI_ITEM_SELECTED | UI_ITEM_FOCUSED;
	}
	cm.rows_gen++;
	cm_bind_rows();
}

/* The status under the list once the rows answer query. */
static void cm_show_empty_status(dd_string query)
{
	if (query.len > 0 && cm.row_count == 0 && !df_is_path(query))
	{
		cm_show_status(df_tt(DF_T_NO_MATCHING_FOLDERS));
	}
}

static void cm_search(void)
{
	const dd_string query = txt_str_trim(df_cs(cm.block.edit_buf));
	cm_show_status(df_string_empty());
	cm.waiting = df_destination_completer_search(cm.completer, query, &cm.results, NULL);
	if (!cm.waiting)
	{
		if (query.len > 0)
		{
			df_array_clear(&cm.results); /* the search was refused: nothing matches */
		}
		cm_build_rows(query.len == 0);
		cm_show_empty_status(query);
	}
}

static void cm_accept(void);

static void cm_on_results(void* ctx)
{
	(void)ctx;
	if (!cm.open || !cm.waiting)
	{
		return; /* a row was picked since the search went out */
	}
	const dd_string query = txt_str_trim(df_cs(cm.block.edit_buf));
	cm.waiting = false;
	cm_build_rows(query.len == 0);
	cm_show_empty_status(query);
	if (cm.accept_when_ready)
	{
		cm.accept_when_ready = false;
		cm_accept(); /* last: it may close the dialog and destroy the completer */
	}
}

/* Makes the row keyed item the one accepted, and the edit's text its path. */
static bool cm_pick(ui_view* view, uint64_t item)
{
	if (item < 1 || item > cm.row_count)
	{
		return false;
	}
	cm.selected = (size_t)(item - 1u);
	cm.waiting = false;
	cm.accept_when_ready = false;
	(void)ui_set_text(view, CM_ID_EDIT, df_cs(cm.rows[cm.selected].path));
	cm_show_status(df_string_empty());
	return true;
}

static void cm_report(dd_status status, dd_string title, dd_string message)
{
	if (status == DD_OK || status == DD_CANCELLED)
	{
		df_frame_set_status(title, message);
		return;
	}
	(void)df_dialog_message(DF_ICON_ERROR, title, message, NULL, NULL);
}

static void cm_on_collision_answer(void* ctx, uint32_t button)
{
	(void)ctx;
	const df_collision_policy answer = button == DF_DIALOG_CUSTOM1   ? DF_COLLISION_AUTO_RENAME
	                                   : button == DF_DIALOG_CUSTOM2 ? DF_COLLISION_REPLACE
	                                                                 : DF_COLLISION_SKIP;
	(void)df_selection_transfer_answer(answer);
}

/* The transfer found items in the way: keep both (the default), replace them, or cancel. */
static void cm_ask(bool is_move, size_t collisions, dd_string first_name)
{
	(void)is_move;
	char text[DF_MESSAGE_CAP];
	const df_dialog_spec spec = {
		.title = df_tt(DF_T_COLLISION_EXISTS),
		.icon = DF_ICON_QUESTION,
		.text = df_format_plural_named(DF_P_WOULD_OVERWRITE_FMT, first_name, (int64_t)collisions, 0, 0,
	                                   dd_slice_of(text, sizeof text)),
		.buttons = {DF_DIALOG_CUSTOM1, DF_DIALOG_CUSTOM2, DF_DIALOG_CANCEL, 0},
		.button_text = {df_tt(DF_T_COLLISION_RENAME), df_tt(DF_T_COLLISION_REPLACE)},
		.default_button = DF_DIALOG_CUSTOM1,
	};
	if (df_dialog_show(&spec, cm_on_collision_answer, NULL) != DD_OK)
	{
		(void)df_selection_transfer_answer(DF_COLLISION_SKIP);
	}
}

static void cm_accept(void)
{
	if (!cm.open || cm.accepted)
	{
		return;
	}
	const dd_string typed = txt_str_trim(df_cs(cm.block.edit_buf));
	dd_string dest;
	if (typed.len > 0 && df_is_path(typed))
	{
		dest = typed;
	}
	else if (typed.len > 0 && cm.waiting)
	{
		cm.accept_when_ready = true;
		return;
	}
	else if (cm.row_count > 0)
	{
		dest = df_cs(cm.rows[cm.selected < cm.row_count ? cm.selected : 0].path);
	}
	else
	{
		char text[DF_MESSAGE_CAP];
		cm_show_status(typed.len > 0
		                   ? df_format1(df_tt(DF_T_IS_NOT_VALID_FOLDER_FMT), typed, dd_slice_of(text, sizeof text))
		                   : df_tt(DF_T_NO_MATCHING_FOLDERS));
		return;
	}

	char folder_buf[DF_PATH_CAP];
	dd_string folder = df_text_copy(dd_slice_of(folder_buf, sizeof folder_buf), dest);
#if defined(_WIN32)
	if (folder.len == 2 && folder.p[1] == ':')
	{
		folder_buf[2] = '\\'; /* a drive's root, not the drive's current folder */
		folder_buf[3] = 0;
		folder = df_cs(folder_buf);
	}
#endif

	df_setting()->show_results = cm.block.open_check.value == UI_CHECK_ON;
	const df_transfer_request request = {
		.dest = folder,
		.is_move = cm.is_move,
		.collisions = DF_COLLISION_AUTO_RENAME,
		.show_results = true,
		.remember = true,
		.report = cm_report,
		.ask = cm_ask,
	};
	const dd_status st = df_view_state_queue_selection_transfer(cm.s, &request);
	if (st == DD_EXISTS)
	{
		cm_show_status(df_tt(DF_T_TRANSFER_BUSY));
		return;
	}
	const dd_string title = df_tt(cm.is_move ? DF_T_COMMAND_MOVE : DF_T_COMMAND_COPY);
	cm.accepted = st == DD_OK;
	ui_view_close(&cm.block.view);
	if (st == DD_NOT_FOUND)
	{
		(void)df_dialog_message(DF_ICON_ERROR, title, df_tt(DF_T_NO_ITEMS_ARE_SELECTED), NULL, NULL);
	}
	else if (st != DD_OK)
	{
		char text[DF_MESSAGE_CAP];
		(void)df_dialog_message(DF_ICON_ERROR, title,
		                        df_format1(df_tt(DF_T_ERROR_CREATE_FILE_FAILED_FMT), folder,
		                                   dd_slice_of(text, sizeof text)),
		                        NULL, NULL);
	}
}

static void cm_browse(void)
{
	const dd_string typed = txt_str_trim(df_cs(cm.block.edit_buf));
	dd_string folder = df_string_empty();
	if (typed.len > 0 && df_is_path(typed))
	{
		folder = typed;
	}
	else if (cm.row_count > 0)
	{
		folder = df_cs(cm.rows[cm.selected < cm.row_count ? cm.selected : 0].path);
	}
	const pf_file_dialog dialog = {
		.kind = PF_DIALOG_FOLDER,
		.window = DF_WINDOW_MAIN,
		.view = &cm.block.view,
		.token = ((uint64_t)CM_BROWSE_TAG << 32) | cm.session,
		.generation = cm.block.view.generation,
		.title = df_tt(DF_T_BROWSE_FOR_FOLDER),
		.folder = folder,
	};
	const dd_status st = pf_file_dialog_show(&dialog);
	if (st != DD_OK)
	{
		df_log(df_cs("copy or move browse"), dd_status_name(st));
	}
}

static void chooser_load_previews(chooser_previews* previews, df_view_state* s, const df_item_set* items)
{
	const size_t count = df_item_set_count(items);
	for (size_t i = 0; i < count && previews->count < CHOOSER_MAX_THUMBS && s->textures != NULL; ++i)
	{
		const df_image* img = df_item_thumbnail_surface(df_item_set_at(items, i));
		if (img == NULL)
		{
			continue;
		}
		/* Publish as stored; orientation is applied when drawing. */
		dd_image_view v = df_image_view(img);
		v.orientation = DD_ORIENTATION_TOP_LEFT;
		if (draw_textures_put(s->textures, v, &previews->textures[previews->count]) == DD_OK)
		{
			previews->thumbs[previews->count++] = df_image_retain(img);
		}
	}
}

static void chooser_clear_previews(chooser_previews* previews, df_view_state* s)
{
	for (size_t i = 0; i < previews->count; ++i)
	{
		draw_textures_remove(s->textures, previews->textures[i]);
		df_image_release(previews->thumbs[i]);
	}
	*previews = (chooser_previews){0};
}

static void chooser_paint_previews(const ui_paint_event* p, const chooser_previews* previews)
{
	if (p == NULL || p->rec == NULL)
	{
		return;
	}
	ui_theme theme;
	ui_theme_defaults(true, &theme);
	const float s = p->scale > 0.0f ? p->scale : 1.0f;
	const int32_t cell = (int32_t)lroundf(CM_THUMB_DIPS * s);
	const int32_t gap = (int32_t)lroundf(CM_THUMB_GAP_DIPS * s);
	const int32_t top = p->pixels.top + (p->pixels.bottom - p->pixels.top - cell) / 2;
	int32_t left = p->pixels.left;
	for (size_t i = 0; i < previews->count; ++i)
	{
		if (left + cell > p->pixels.right)
		{
			break;
		}
		const ld_rect box = {left, top, left + cell, top + cell};
		const dd_image_view v = df_image_view(previews->thumbs[i]);
		if (previews->textures[i].generation != 0 && v.width > 0 && v.height > 0)
		{
			const dd_orientation o = df_setting()->show_rotated ? v.orientation : DD_ORIENTATION_TOP_LEFT;
			const bool swaps = dd_orientation_swaps_axes(o);
			const float w = (float)(swaps ? v.height : v.width);
			const float h = (float)(swaps ? v.width : v.height);
			const float k = fminf((float)cell / w, (float)cell / h);
			const int32_t dw = (int32_t)lroundf(w * k);
			const int32_t dh = (int32_t)lroundf(h * k);
			const ld_rect dst = {box.left + (cell - dw) / 2, box.top + (cell - dh) / 2, box.left + (cell - dw) / 2 + dw,
			                     box.top + (cell - dh) / 2 + dh};
			const draw_quad quad = df_oriented_quad(dst, o);
			draw_list_image_quad(p->rec, previews->textures[i], &quad, (ld_rect){0, 0, 0, 0}, 1.0f,
			                     DRAW_SAMPLER_BILINEAR);
		}
		else
		{
			draw_list_fill_rect(p->rec, box, ui_color_draw(theme.raised));
		}
		left += cell + gap;
	}
}

/* Everything the dialog holds goes back: the completer first, as its results land in cm.results. */
static void cm_release(void)
{
	cm.open = false;
	cm.waiting = false;
	cm.accept_when_ready = false;
	if (cm.completer != NULL)
	{
		df_destination_completer_destroy(cm.completer);
		cm.completer = NULL;
	}
	df_array_free(&cm.results);
	chooser_clear_previews(&cm.previews, cm.s);
	cm.row_count = 0;
	cm.selected = 0;
	cm.s = NULL;
}

/* Up and Down in the edit move the list's selection and put its folder in the edit, as the old dialog's did. */
static void cm_step(ui_view* view, int32_t delta)
{
	const size_t at = dlg_step_row(cm.selected, cm.row_count, delta);
	for (size_t r = 0; r < cm.row_count; ++r)
	{
		cm.rows[r].ui_state = 0;
	}
	cm.rows[at].ui_state = UI_ITEM_SELECTED | UI_ITEM_FOCUSED;
	cm.rows_gen++;
	cm_bind_rows();
	(void)cm_pick(view, cm.rows[at].key);
	ui_reveal(view, CM_ID_LIST, cm.rows[at].key);
}

static uint32_t cm_dialog_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)app;
	switch (e->type)
	{
	case UI_EV_CHANGE:
		if (e->id == CM_ID_EDIT)
		{
			cm.accept_when_ready = false;
			cm_search();
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_KEY:
		if (e->id == CM_ID_EDIT && cm.row_count > 0)
		{
			const int32_t step = dlg_list_key_step(e);
			if (step != 0)
			{
				cm_step(view, step);
				return UI_DONE;
			}
		}
		return UI_DEFAULT;

	case UI_EV_COMMIT:
		/* Not the edit's commit as the keyboard leaves it (via none): only Enter accepts. */
		if ((e->id == CM_ID_EDIT && e->via != UI_VIA_NONE) || e->id == CM_ID_LIST)
		{
			if (e->id == CM_ID_LIST)
			{
				(void)cm_pick(view, e->item);
			}
			cm_accept();
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_SELECT:
		if (e->id == CM_ID_LIST && cm_pick(view, e->item))
		{
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_OPEN:
		if (e->id == CM_ID_LIST)
		{
			(void)cm_pick(view, e->item);
			cm_accept();
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_PRESS:
		if (e->id == CM_ID_ACCEPT)
		{
			cm_accept();
			return UI_DONE;
		}
		if (e->id == CM_ID_CANCEL || e->id == CM_ID_CLOSE)
		{
			ui_view_close(view);
			return UI_DONE;
		}
		if (e->id == CM_ID_BROWSE)
		{
			cm_browse();
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_POSTED:
		if (e->in.posted.token == (((uint64_t)CM_BROWSE_TAG << 32) | cm.session) &&
		    e->in.posted.generation == view->generation && cm.open)
		{
			const pf_paths_block* picked = pf_paths_check(e->in.posted.payload);
			if (picked != NULL && (picked->flags & PF_PATHS_CANCELLED) == 0 && pf_paths_count(picked) > 0)
			{
				(void)ui_set_text(view, CM_ID_EDIT, pf_paths_at(picked, 0));
				cm.accept_when_ready = false;
				cm_search();
			}
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_CANCEL: ui_view_close(view); return UI_DONE;

	case UI_EV_PAINT:
		if (e->id == CM_ID_PREVIEWS)
		{
			chooser_paint_previews(&e->in.paint, &cm.previews);
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_Q_TOOLTIP:
		if (e->id == CM_ID_BROWSE)
		{
			(void)ui_reply_text(reply, df_tt(DF_T_BROWSE_FOR_FOLDER));
			return UI_ANSWERED;
		}
		return UI_DEFAULT;

	case UI_EV_CLOSED:
		df_dialog_untrack(view);
		cm_release();
		return UI_DONE;

	default: return UI_DEFAULT;
	}
}

void df_copy_move_invoke(df_view_state* s, bool is_move)
{
	if (s == NULL)
	{
		return;
	}
	const dd_string title = df_tt(is_move ? DF_T_CHOOSER_MOVE_TO : DF_T_CHOOSER_COPY_TO);
	if (df_selection_transfer_pending())
	{
		df_frame_set_status(title, df_tt(DF_T_TRANSFER_BUSY));
		return;
	}
	if (cm.open)
	{
		(void)ui_focus(&cm.block.view, CM_ID_EDIT);
		return;
	}
	ui_window* w = df_dialog_window();
	if (w == NULL)
	{
		return;
	}

	memset(&cm.block, 0, sizeof cm.block);
	cm.block.view.def = cm_def;
	cm.block.view.count = (uint32_t)(sizeof cm_def / sizeof cm_def[0]);
	cm.block.view.size = (uint32_t)sizeof cm.block;
	cm.block.view.name = df_cs("copy_move");
	cm.session++;
	cm.is_move = is_move;
	cm.s = s;

	const df_item_set* items = df_view_state_selected_items(s);
	const size_t count = df_item_set_count(items);
	(void)df_text_copy(dd_slice_of(cm.block.title_buf, sizeof cm.block.title_buf), title);
	(void)df_text_copy(dd_slice_of(cm.block.accept_buf, sizeof cm.block.accept_buf),
	                   df_tt(is_move ? DF_T_MENU_MOVE : DF_T_COMMAND_EDIT_COPY));
	(void)df_format_plural_named(is_move ? DF_P_MOVE_FMT : DF_P_COPY_FMT, df_item_set_first_name(items), (int64_t)count,
	                             df_item_set_file_size(items), 0,
	                             dd_slice_of(cm.block.message_buf, sizeof cm.block.message_buf));
	cm.block.open_check.value = df_setting()->show_results ? UI_CHECK_ON : UI_CHECK_OFF;

	chooser_load_previews(&cm.previews, s, items);
	if (cm.previews.count == 0)
	{
		cm.block.previews.control.flags |= UI_HIDDEN;
	}
	cm.block.status_label.control.flags |= UI_HIDDEN;

	df_array_init(&cm.results, sizeof(df_match_candidate));
	cm.completer = df_destination_completer_create(s);
	if (cm.completer != NULL)
	{
		df_destination_completer_set_on_results(cm.completer, cm_on_results, NULL);
	}
	cm.row_count = 0;
	cm.selected = 0;
	cm.waiting = false;
	cm.accept_when_ready = false;
	cm.accepted = false;
	cm.open = true;

	const ui_dialog_desc desc = {
		.title = title,
		.size = {600.0f, 540.0f},
		.flags = UI_DIALOG_MODAL | UI_DIALOG_DRAWN_CAPTION,
	};
	if (ui_dialog_show(w, &cm.block.view, cm_dialog_fn, NULL, &desc) != DD_OK)
	{
		cm_release();
		return;
	}
	df_dialog_track(&cm.block.view, false);
	cm_search(); /* empty: the recent folders, the newest selected */
	ui_update_view(&cm.block.view);
	(void)ui_focus(&cm.block.view, CM_ID_EDIT);
}

/* ---- Open With dialog ---------------------------------------------------------------------------------------- */

/* Old Diffractor's Open With: an edit over the tools and the applications that open the selection, the recent ones
   first. Typing filters the list, Up and Down step it, and accepting runs the chosen row once the dialog has gone. */

enum
{
	OW_MAX_ENTRIES = 32
};

enum
{
	OW_ID_ROOT = 1,
	OW_ID_PREVIEWS,
	OW_ID_TITLE,
	OW_ID_EDIT,
	OW_ID_LIST,
	OW_ID_STATUS,
	OW_ID_ACCEPT,
	OW_ID_CANCEL,
	OW_ID_CLOSE,
	OW_ID_MESSAGE
};

typedef struct ow_entry
{
	bool is_command;
	df_command cmd;
	dd_string assoc_name; /* interned */
	char label[DF_LINE_CAP];
	int32_t weight;
	uint32_t recent; /* 1 for the application run last from here, 2 the one before; 0 for one not recent */
	uint32_t icon;
} ow_entry;

typedef struct ow_row
{
	uint64_t key; /* its entry's index + 1 */
	char title[DF_LINE_CAP];
	char badge[32];
	uint32_t icon;
	uint8_t ui_state;
} ow_row;

typedef struct ow_block
{
	ui_view view;
	ui_box_state root;
	ui_canvas_state previews;
	ui_label_state message_label;
	char message_buf[DF_MESSAGE_CAP];
	ui_label_state title_label;
	char title_buf[DF_LINE_CAP];
	ui_edit_state edit;
	char edit_buf[DF_LINE_CAP];
	char edit_undo[DF_LINE_CAP];
	ui_list_state list;
	ui_label_state status_label;
	char status_buf[DF_MESSAGE_CAP];
	ui_separator_state sep;
	ui_button_state accept_btn;
	ui_button_state cancel_btn;
	ui_button_state close_btn;
} ow_block;

/* The dialog's, on the UI thread. The block is ui's from the show until UI_EV_CLOSED. */
static struct
{
	bool open;
	bool has_choice; /* accepted: chosen runs once the dialog has gone */
	ow_entry chosen;
	df_view_state* s;
	dd_string ext; /* interned: the extension whose applications are listed */
	ow_entry entries[OW_MAX_ENTRIES];
	size_t entry_count;
	ow_row rows[OW_MAX_ENTRIES];
	size_t row_count;
	size_t selected;
	uint32_t rows_gen;
	chooser_previews previews;
	ow_block block;
} ow;

/* The platform's, unless a test lends its own. */
static void (*ow_list_handlers)(dd_string extension, df_array* out) = df_platform_assoc_handlers;
static bool (*ow_invoke_handler)(dd_string extension, dd_string handler_name,
                                 dd_view_string paths) = df_platform_invoke_assoc_handler;

static const df_command ow_tools[] = {
	DF_CMD_TOOL_LOCATE,
	DF_CMD_TOOL_ADJUST_DATE,
	DF_CMD_TOOL_BURN,
	DF_CMD_TOOL_CONVERT,
	DF_CMD_TOOL_DESKTOP_BACKGROUND,
	DF_CMD_TOOL_SHARE,
	DF_CMD_PRINT,
	DF_CMD_TOOL_ROTATE_ANTICLOCKWISE,
	DF_CMD_TOOL_ROTATE_CLOCKWISE,
	DF_CMD_TOOL_EDIT_METADATA,
};

static const ui_field ow_fields[] = {
	{.use = UI_USE_KEY, .type = UI_TYPE_U64, .at = offsetof(ow_row, key)},
	{.use = UI_USE_TITLE, .type = UI_TYPE_CHARS, .at = offsetof(ow_row, title), .size = sizeof(((ow_row*)0)->title)},
	{.use = UI_USE_ICON, .type = UI_TYPE_U32, .at = offsetof(ow_row, icon)},
	{.use = UI_USE_COLUMN,
     .type = UI_TYPE_CHARS,
     .at = offsetof(ow_row, badge),
     .size = sizeof(((ow_row*)0)->badge),
     .flags = UI_FIELD_RIGHT},
	{.use = UI_USE_STATE, .type = UI_TYPE_U8, .at = offsetof(ow_row, ui_state)},
};

static const ui_def ow_def[] = {
	{.kind = UI_COLUMN,
     .id = OW_ID_ROOT,
     .children = 7,
     .pad = 16,
     .gap = DF_GAP_GROUP,
     .flags = UI_CAPTION,
     .state = offsetof(ow_block, root)},
	{.kind = UI_ROW, .children = 2},
	{.kind = UI_LABEL,
     .id = OW_ID_TITLE,
     .grow = 1,
     .style = UI_TEXT_HEADING,
     .state = offsetof(ow_block, title_label),
     .buffer = offsetof(ow_block, title_buf),
     .capacity = sizeof(((ow_block*)0)->title_buf)},
	{.kind = UI_BUTTON,
     .id = OW_ID_CLOSE,
     .icon = DF_ICON_CLOSE,
     .label = DF_T_BUTTON_CLOSE,
     .width = 32,
     .height = 32,
     .style = UI_BUTTON_ICON,
     .flags = UI_NO_FOCUS | UI_BUTTON_ICON_ONLY,
     .state = offsetof(ow_block, close_btn)},
	{.kind = UI_ROW, .children = 2, .gap = 12},
	{.kind = UI_CANVAS, .id = OW_ID_PREVIEWS, .width = 180, .height = 68, .state = offsetof(ow_block, previews)},
	{.kind = UI_LABEL,
     .id = OW_ID_MESSAGE,
     .grow = 1,
     .flags = UI_WRAP,
     .state = offsetof(ow_block, message_label),
     .buffer = offsetof(ow_block, message_buf),
     .capacity = sizeof(((ow_block*)0)->message_buf)},
	{.kind = UI_EDIT,
     .id = OW_ID_EDIT,
     .style = UI_EDIT_SEARCH,
     .label = DF_T_SEARCH_APPS_TOOLS,
     .flags = UI_FOCUSABLE,
     .state = offsetof(ow_block, edit),
     .buffer = offsetof(ow_block, edit_buf),
     .capacity = sizeof(((ow_block*)0)->edit_buf),
     .extra = offsetof(ow_block, edit_undo),
     .extra_capacity = sizeof(((ow_block*)0)->edit_undo)},
	{.kind = UI_LIST,
     .id = OW_ID_LIST,
     .height = 300,
     .grow = 1,
     .flags = UI_FOCUSABLE | UI_BORDER,
     .state = offsetof(ow_block, list)},
	{.kind = UI_LABEL,
     .id = OW_ID_STATUS,
     .flags = UI_WRAP,
     .state = offsetof(ow_block, status_label),
     .buffer = offsetof(ow_block, status_buf),
     .capacity = sizeof(((ow_block*)0)->status_buf)},
	{.kind = UI_SEPARATOR, .state = offsetof(ow_block, sep)},
	{.kind = UI_ROW, .children = 3, .gap = 8, .align = UI_JUSTIFY_END},
	{.kind = UI_SPACER, .grow = 1},
	{.kind = UI_BUTTON,
     .id = OW_ID_ACCEPT,
     .min_width = 88,
     .label = DF_T_COMMAND_OPEN,
     .flags = UI_FOCUSABLE | UI_PRIMARY,
     .state = offsetof(ow_block, accept_btn)},
	{.kind = UI_BUTTON,
     .id = OW_ID_CANCEL,
     .min_width = 88,
     .label = DF_T_BUTTON_CANCEL,
     .flags = UI_FOCUSABLE | UI_CANCEL,
     .state = offsetof(ow_block, cancel_btn)},
};

static void ow_show_status(dd_string text)
{
	(void)ui_set_text(&ow.block.view, OW_ID_STATUS, text);
	ui_show(&ow.block.view, OW_ID_STATUS, text.len > 0);
}

static void ow_bind_rows(void)
{
	const ui_binding binding = {
		.fields = ow_fields,
		.field_count = (uint32_t)(sizeof ow_fields / sizeof ow_fields[0]),
		.records = ow.rows,
		.count = (uint32_t)ow.row_count,
		.stride = sizeof ow.rows[0],
		.generation = ow.rows_gen,
	};
	const dd_status st = ui_bind(&ow.block.view, OW_ID_LIST, binding);
	if (st != DD_OK)
	{
		df_log(df_cs("open with binding"), dd_status_name(st));
	}
}

/* A new entry labelled "name (kind)", or NULL where the entries are full or one is labelled so already. */
static ow_entry* ow_add_entry(dd_string name, dd_string kind)
{
	if (name.len == 0 || ow.entry_count >= OW_MAX_ENTRIES)
	{
		return NULL;
	}
	ow_entry* e = &ow.entries[ow.entry_count];
	memset(e, 0, sizeof *e);
	const dd_slice_u8 label = dd_slice_of(e->label, sizeof e->label);
	(void)df_text_copy(label, name);
	(void)df_text_append(label, df_cs(" ("));
	(void)df_text_append(label, kind);
	(void)df_text_append(label, df_cs(")"));
	for (size_t i = 0; i < ow.entry_count; ++i)
	{
		if (df_text_ieq(df_cs(ow.entries[i].label), df_cs(e->label)))
		{
			return NULL;
		}
	}
	ow.entry_count++;
	return e;
}

/* Where label stands among the recent applications: 1 for the newest, 0 for one not among them. */
static uint32_t ow_recent_rank(const df_recent_state* recent, dd_string label)
{
	for (size_t i = recent->count; i > 0; --i)
	{
		if (df_text_ieq(recent->items[i - 1u], label))
		{
			return (uint32_t)(recent->count - (i - 1u));
		}
	}
	return 0;
}

/* The tools enabled for the selection, and the applications that open its one extension. */
static void ow_gather(df_view_state* s)
{
	ow.entry_count = 0;
	ow.ext = df_string_empty();
	const dd_string tool_kind = df_tt(DF_T_OPEN_WITH_TOOL);
	for (size_t i = 0; i < sizeof ow_tools / sizeof ow_tools[0]; ++i)
	{
		if (!df_command_enabled(ow_tools[i]))
		{
			continue;
		}
		ow_entry* e = ow_add_entry(df_command_text(ow_tools[i]), tool_kind);
		if (e != NULL)
		{
			const uint32_t icon = df_command_icon(ow_tools[i]);
			e->is_command = true;
			e->cmd = ow_tools[i];
			e->weight = 1;
			e->icon = icon != 0 ? icon : (uint32_t)DF_ICON_NEXT;
		}
	}
	if (df_item_set_single_file_extension(&s->selected) && df_item_set_count(&s->selected) > 0)
	{
		ow.ext = df_intern(df_item_extension(df_item_set_at(&s->selected, 0)));
		df_array handlers;
		df_array_init(&handlers, sizeof(df_assoc_handler));
		ow_list_handlers(ow.ext, &handlers);
		const dd_string app_kind = df_tt(DF_T_OPEN_WITH_APP);
		for (size_t i = 0; i < handlers.count; ++i)
		{
			const df_assoc_handler* h = (const df_assoc_handler*)df_array_at(&handlers, i);
			ow_entry* e = ow_add_entry(h->name, app_kind);
			if (e != NULL)
			{
				e->assoc_name = df_intern(h->name);
				e->weight = h->weight;
				e->icon = DF_ICON_APP;
			}
		}
		df_array_free(&handlers);
	}
	for (size_t i = 0; i < ow.entry_count; ++i)
	{
		ow.entries[i].recent = ow_recent_rank(&s->recent_apps, df_cs(ow.entries[i].label));
	}
}

/* Whether label holds each of query's words, in any order and any case. */
static bool ow_matches(dd_string label, dd_string query)
{
	size_t i = 0;
	while (i < query.len)
	{
		while (i < query.len && (query.p[i] == ' ' || query.p[i] == '\t'))
		{
			++i;
		}
		const size_t start = i;
		while (i < query.len && query.p[i] != ' ' && query.p[i] != '\t')
		{
			++i;
		}
		if (i > start && !txt_contains(label, (dd_string){query.p + start, i - start}))
		{
			return false;
		}
	}
	return true;
}

/* Whether entry a lists before b: the recent ones first, the newest first; then the most used; then by name. */
static bool ow_before(const ow_entry* a, const ow_entry* b)
{
	if ((a->recent != 0) != (b->recent != 0))
	{
		return a->recent != 0;
	}
	if (a->recent != b->recent)
	{
		return a->recent < b->recent;
	}
	if (a->weight != b->weight)
	{
		return a->weight > b->weight;
	}
	return txt_icmp(df_cs(a->label), df_cs(b->label)) < 0;
}

/* The rows for the entries that hold each word typed, in the order ow_before puts them, the first selected. */
static void ow_build_rows(void)
{
	const dd_string query = txt_str_trim(df_cs(ow.block.edit_buf));
	size_t order[OW_MAX_ENTRIES];
	size_t n = 0;
	for (size_t i = 0; i < ow.entry_count; ++i)
	{
		if (!ow_matches(df_cs(ow.entries[i].label), query))
		{
			continue;
		}
		size_t at = n++;
		while (at > 0 && ow_before(&ow.entries[i], &ow.entries[order[at - 1u]]))
		{
			order[at] = order[at - 1u];
			--at;
		}
		order[at] = i;
	}
	for (size_t r = 0; r < n; ++r)
	{
		const ow_entry* e = &ow.entries[order[r]];
		ow_row* row = &ow.rows[r];
		memset(row, 0, sizeof *row);
		row->key = (uint64_t)order[r] + 1u;
		(void)df_text_copy(dd_slice_of(row->title, sizeof row->title), df_cs(e->label));
		if (e->recent != 0)
		{
			(void)df_text_copy(dd_slice_of(row->badge, sizeof row->badge), df_tt(DF_T_RECENT));
		}
		row->icon = e->icon;
	}
	ow.row_count = n;
	ow.selected = 0;
	if (n > 0)
	{
		ow.rows[0].ui_state = UI_ITEM_SELECTED | UI_ITEM_FOCUSED;
	}
	ow.rows_gen++;
	ow_bind_rows();
	ow_show_status(n == 0 ? df_tt(DF_T_NO_MATCHING_APPS) : df_string_empty());
}

/* The row keyed item, or row_count where there is none. */
static size_t ow_row_of(uint64_t item)
{
	for (size_t r = 0; r < ow.row_count; ++r)
	{
		if (ow.rows[r].key == item)
		{
			return r;
		}
	}
	return ow.row_count;
}

/* Up and Down in the edit move the list's selection, as the old dialog's did. */
static void ow_step(ui_view* view, int32_t delta)
{
	const size_t at = dlg_step_row(ow.selected, ow.row_count, delta);
	for (size_t r = 0; r < ow.row_count; ++r)
	{
		ow.rows[r].ui_state = 0;
	}
	ow.rows[at].ui_state = UI_ITEM_SELECTED | UI_ITEM_FOCUSED;
	ow.selected = at;
	ow.rows_gen++;
	ow_bind_rows();
	ui_reveal(view, OW_ID_LIST, ow.rows[at].key);
}

/* Takes the selected row as the choice and closes: it runs as the dialog goes. */
static void ow_accept(ui_view* view)
{
	if (!ow.open || ow.has_choice)
	{
		return;
	}
	if (ow.row_count == 0)
	{
		ow_show_status(df_tt(DF_T_NO_MATCHING_APPS));
		return;
	}
	const size_t entry = (size_t)(ow.rows[ow.selected < ow.row_count ? ow.selected : 0].key - 1u);
	if (entry >= ow.entry_count)
	{
		return;
	}
	ow.chosen = ow.entries[entry];
	ow.has_choice = true;
	ui_view_close(view);
}

/* Runs what was chosen, now the dialog has gone, and remembers it among the recent applications. */
static void ow_run(df_view_state* s, const ow_entry* chosen, dd_string ext)
{
	bool ran = true;
	if (chosen->is_command)
	{
		(void)df_commands_run(chosen->cmd, 0);
	}
	else
	{
		df_array paths;
		df_array_init(&paths, sizeof(dd_string));
		ran = df_item_set_file_paths(&s->selected, false, &paths) == DD_OK &&
		      df_item_set_folder_paths(&s->selected, &paths) == DD_OK && paths.count > 0 &&
		      ow_invoke_handler(ext, chosen->assoc_name, (dd_view_string){(const dd_string*)paths.p, paths.count});
		df_array_free(&paths);
		if (!ran)
		{
			(void)df_dialog_message(DF_ICON_ERROR, df_tt(DF_T_OPEN_WITH_TITLE), df_tt(DF_T_OPEN_WITH_FAILED), NULL,
			                        NULL);
		}
	}
	if (ran)
	{
		df_recent_state_add(&s->recent_apps, df_intern(df_cs(chosen->label)));
	}
}

static uint32_t ow_dialog_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)app;
	(void)reply;
	switch (e->type)
	{
	case UI_EV_PAINT:
		if (e->id == OW_ID_PREVIEWS)
		{
			chooser_paint_previews(&e->in.paint, &ow.previews);
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_CHANGE:
		if (e->id == OW_ID_EDIT)
		{
			ow_build_rows();
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_KEY:
		if (e->id == OW_ID_EDIT && ow.row_count > 0)
		{
			const int32_t step = dlg_list_key_step(e);
			if (step != 0)
			{
				ow_step(view, step);
				return UI_DONE;
			}
		}
		return UI_DEFAULT;

	case UI_EV_COMMIT:
		/* Not the edit's commit as the keyboard leaves it (via none): only Enter accepts. */
		if ((e->id == OW_ID_EDIT && e->via != UI_VIA_NONE) || e->id == OW_ID_LIST)
		{
			if (e->id == OW_ID_LIST && ow_row_of(e->item) < ow.row_count)
			{
				ow.selected = ow_row_of(e->item);
			}
			ow_accept(view);
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_SELECT:
		if (e->id == OW_ID_LIST)
		{
			if (ow_row_of(e->item) < ow.row_count)
			{
				ow.selected = ow_row_of(e->item);
			}
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_OPEN:
		if (e->id == OW_ID_LIST)
		{
			if (ow_row_of(e->item) < ow.row_count)
			{
				ow.selected = ow_row_of(e->item);
				ow_accept(view);
			}
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_PRESS:
		if (e->id == OW_ID_ACCEPT)
		{
			ow_accept(view);
			return UI_DONE;
		}
		if (e->id == OW_ID_CANCEL || e->id == OW_ID_CLOSE)
		{
			ui_view_close(view);
			return UI_DONE;
		}
		return UI_DEFAULT;

	case UI_EV_CANCEL: ui_view_close(view); return UI_DONE;

	case UI_EV_CLOSED:
	{
		/* Off the dialogs first: a tool's command is not run while one shows. */
		df_dialog_untrack(view);
		df_view_state* s = ow.s;
		const bool run = ow.has_choice && s != NULL;
		const ow_entry chosen = ow.chosen;
		const dd_string ext = ow.ext;
		chooser_clear_previews(&ow.previews, s);
		ow.open = false;
		ow.has_choice = false;
		ow.s = NULL;
		ow.entry_count = 0;
		ow.row_count = 0;
		ow.selected = 0;
		if (run)
		{
			ow_run(s, &chosen, ext);
		}
		return UI_DONE;
	}

	default: return UI_DEFAULT;
	}
}

void df_open_with_invoke(df_view_state* s)
{
	if (s == NULL)
	{
		return;
	}
	const dd_string title = df_tt(DF_T_COMMAND_OPEN_WITH);
	df_view_state_pause(s);
	if (!df_can_process_selection_or_explain(s, title, DF_PROCESS_LOCAL_FILE_OR_FOLDER))
	{
		return;
	}
	if (ow.open)
	{
		(void)ui_focus(&ow.block.view, OW_ID_EDIT);
		return;
	}
	ui_window* w = df_dialog_window();
	if (w == NULL)
	{
		return;
	}

	memset(&ow.block, 0, sizeof ow.block);
	ow.block.view.def = ow_def;
	ow.block.view.count = (uint32_t)(sizeof ow_def / sizeof ow_def[0]);
	ow.block.view.size = (uint32_t)sizeof ow.block;
	ow.block.view.name = df_cs("open_with");
	(void)df_text_copy(dd_slice_of(ow.block.title_buf, sizeof ow.block.title_buf), title);
	const df_item_set* items = df_view_state_selected_items(s);
	const size_t count = df_item_set_count(items);
	const dd_slice_u8 message = dd_slice_of(ow.block.message_buf, sizeof ow.block.message_buf);
	if (count == 1)
	{
		(void)df_text_copy(message, df_item_set_first_name(items));
	}
	else
	{
		(void)df_format_plural(DF_P_TITLE_ITEM_COUNT_FMT, (int64_t)count, 0, message);
	}
	chooser_load_previews(&ow.previews, s, items);
	if (ow.previews.count == 0)
	{
		ow.block.previews.control.flags |= UI_HIDDEN;
	}
	ow.block.status_label.control.flags |= UI_HIDDEN;

	ow.s = s;
	ow.has_choice = false;
	ow.row_count = 0;
	ow.selected = 0;
	ow_gather(s);
	ow.open = true;

	const ui_dialog_desc desc = {
		.title = title,
		.size = {600.0f, 540.0f},
		.flags = UI_DIALOG_MODAL | UI_DIALOG_DRAWN_CAPTION,
	};
	if (ui_dialog_show(w, &ow.block.view, ow_dialog_fn, NULL, &desc) != DD_OK)
	{
		chooser_clear_previews(&ow.previews, s);
		ow.open = false;
		ow.s = NULL;
		ow.entry_count = 0;
		return;
	}
	df_dialog_track(&ow.block.view, false);
	ow_build_rows();
	ui_update_view(&ow.block.view);
	(void)ui_focus(&ow.block.view, OW_ID_EDIT);
}

void df_open_with_set_handlers_for_test(void (*list)(dd_string extension, df_array* out),
                                        bool (*invoke)(dd_string extension, dd_string handler_name,
                                                       dd_view_string paths))
{
	ow_list_handlers = list != NULL ? list : df_platform_assoc_handlers;
	ow_invoke_handler = invoke != NULL ? invoke : df_platform_invoke_assoc_handler;
}
