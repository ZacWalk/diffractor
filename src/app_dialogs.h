// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The dialogs commands open that are features in their own right - the update offer, the
// keyboard reference, About, index maintenance, sharing, Open With and Copy or Move to Folder. app_commands.c
// registers the commands that open them; the settings themselves are the Options view's (view_options.h).

#ifndef DF_APP_DIALOGS_H
#define DF_APP_DIALOGS_H

#include "df_base.h"
#include "libdesktop/sys/info.h"
#include "model_items.h"

#ifdef __cplusplus
extern "C"
{
#endif

struct df_view_state;

enum
{
	/* The longest an update check may take in all, asked for or daily. */
	DF_UPDATE_CHECK_TIMEOUT_MS = 30 * 1000
};

/* The installer an update fetches from diffractor.com: the 32-bit build's on 32-bit Windows, the 64-bit build's on
   any other. Returns static text. */
dd_string df_update_installer_name(sys_machine_arch machine);

/* Checks online for a newer version and offers to download and install it. No-op when df_package_updates() is true.
   UI thread only. */
void df_show_update_dialog(struct df_view_state* s);

/* Shows the keyboard reference dialog: the keys of the commands that have them, each under its group, with Copy to
   Clipboard. UI thread only. */
void df_show_keyboard_reference(void);

/* Shows the About dialog (version, documentation, keyboard reference, donate, support, send diagnostics).
   UI thread only. */
void df_about_invoke(struct df_view_state* s);

/* Gathers application diagnostics, zips the current and previous log files, and posts them to diffractor.com/crash,
   behind a dialog that can cancel it. No-op while one is being sent. UI thread only. */
void df_send_info(const struct df_view_state* s);

/* Cancels the update check, download or diagnostics report under way, so closing does not wait for the server. Its
   result is ignored. UI thread only. */
void df_dialogs_stop_web(void);

/* Checks the index database, then offers to defragment or reset it, each behind its own dialog. UI thread only. */
void df_index_maintenance_invoke(const struct df_view_state* s);

/* Shows the Share or Email dialog for the current selection and prepares/sends outgoing files. UI thread only. */
void df_share_invoke(struct df_view_state* s);

/* Captures the current display image and offers to set it as the desktop wallpaper. UI thread only. */
void df_desktop_background_invoke(struct df_view_state* s);

/* Scans for removable drives and offers to eject them. UI thread only. */
void df_eject_invoke(struct df_view_state* s);

/* Shows the Open With dialog for the current selection: a box that filters a list of the tools and the applications
   that open it, the recent ones first. Running one is remembered among the recent applications. UI thread only. */
void df_open_with_invoke(struct df_view_state* s);

/* Tests lend the Open With dialog their own lister and launcher of the applications that open an extension, which
   stand for df_platform_assoc_handlers and df_platform_invoke_assoc_handler; NULL puts the platform's back. */
void df_open_with_set_handlers_for_test(void (*list)(dd_string extension, df_array* out),
                                        bool (*invoke)(dd_string extension, dd_string handler_name,
                                                       dd_view_string paths));

/* Shows the Copy to Folder or Move to Folder dialog for the current selection: a box for the destination over a list
   of the folders it matches, the recent destinations while it is empty. Accepting queues the transfer, which asks
   before writing over anything and runs off the UI thread. UI thread only. */
void df_copy_move_invoke(struct df_view_state* s, bool is_move);

/* Captures the current video/display frame and prompts for a location to save it. UI thread only. */
void df_capture_invoke(struct df_view_state* s);

/* Invokes the platform scanner (WIA) and opens the scanned image if successful. UI thread only. */
void df_scan_invoke(struct df_view_state* s);

#ifdef __cplusplus
}
#endif

#endif
