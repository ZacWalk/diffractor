// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The address box's completions and predictions. Ranks history, recent folders, tags, index vocabulary,
// occasions and scoped values (tag:, with:, original:, ...) on DF_QUEUE_AUTO_COMPLETE, counting what each finds
// through df_search_counter with a cancellation version, before publishing them for UI_Q_COMPLETIONS through
// ui_controls.h's df_address_box_fill_completions. Matching items supply next-term refinements; person rows can
// receive a cached thumbnail crop after publication.

#ifndef DF_APP_SEARCH_H
#define DF_APP_SEARCH_H

#include "app_match.h"
#include "df_base.h"
#include "libdesktop/ui/event.h"

#ifdef __cplusplus
extern "C"
{
#endif

struct df_view_state;

enum
{
	DF_SEARCH_MAX_PREDICTIONS = 25
};

/* Initializes known vocabulary weights from vs (history, recent folders/tags, write folder, key scopes). UI thread. */
void df_search_auto_complete_init(struct df_view_state* vs);

/* Cancels any in-flight completion and counting pass and clears known/cached candidates. UI thread. */
void df_search_auto_complete_clear(void);

/* Releases all memory and cached portraits held by the search autocomplete module. UI thread / shutdown. */
void df_search_auto_complete_reset(void);

/* Requests asynchronous completions for query on DF_QUEUE_AUTO_COMPLETE; results are posted back to the UI thread
   and trigger UI update / portrait loading. UI thread. */
void df_search_auto_complete_request(struct df_view_state* vs, dd_string query);

/* Answers UI_Q_COMPLETIONS into reply from the latest published candidates via df_address_box_fill_completions.
   Returns UI_ANSWERED if candidates were written, or UI_DEFAULT otherwise. UI thread. */
uint32_t df_search_auto_complete_answer(ui_reply* reply);

/* What choosing a listed completion opens: a row shown by its label (an occasion) opens its search, any other the text
   chosen. The result is text, or lies in out. UI thread. */
dd_string df_search_auto_complete_chosen(uint64_t item, dd_string text, dd_slice_u8 out);

/* Runs the completion and counting pass synchronously into out_candidates (df_array of df_match_candidate) with
   strings allocated in out_arena, for headless tests without a window. */
void df_search_auto_complete_run_sync(struct df_view_state* vs, dd_string query, df_array* out_candidates,
                                      dd_arena* out_arena);

/* Returns the cached 40px portrait tile for face, or NULL if not yet decoded. Retained by the module until reset
   or overview change. UI thread. */
const df_image* df_search_auto_complete_portrait(uint32_t face);

uint32_t df_search_auto_complete_deliveries_for_test(void);

typedef struct df_destination_completer df_destination_completer;

typedef void (*df_dest_list_children_fn)(void* ctx, dd_string folder, df_array* out_folders);
typedef void (*df_dest_read_places_fn)(void* ctx, bool show_hidden, df_array* out_places);

/* Creates a destination folder auto-completer over vs and folders (view of df_folder_count). Caller frees with
   df_destination_completer_destroy. UI thread. */
df_destination_completer* df_make_destination_folder_auto_complete_for_test(struct df_view_state* vs,
                                                                            const df_array* folders,
                                                                            df_dest_list_children_fn list_children,
                                                                            void* list_ctx);

/* Creates a destination folder auto-completer over the folders vs knows: indexed, listed, recent and visited ones,
   and the places on this computer. Caller frees with df_destination_completer_destroy. UI thread. */
df_destination_completer* df_destination_completer_create(struct df_view_state* vs);

/* fn runs on the UI thread after a non-empty search has filled its candidates, and only for the latest search. It may
   search again or destroy the completer. */
void df_destination_completer_set_on_results(df_destination_completer* completer, void (*fn)(void* ctx), void* ctx);

void df_destination_completer_set_places_reader_for_test(df_destination_completer* completer, df_dest_read_places_fn fn,
                                                         void* ctx);

/* Searches for destination folder completions matching query. Empty query fills out_candidates immediately with
   recent destinations; non-empty query posts work on DF_QUEUE_WORK and delivers results on the UI thread into
   out_candidates (if non-NULL). True when work was posted, so on_results should follow; false for an empty query,
   which was answered at once, or for work refused. UI thread. */
bool df_destination_completer_search(df_destination_completer* completer, dd_string query, df_array* out_candidates,
                                     void* unused);

/* Destroys completer and marks any in-flight completion work stale. UI thread. */
void df_destination_completer_destroy(df_destination_completer* completer);

#ifdef __cplusplus
}
#endif

#endif
