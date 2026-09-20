// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Tutorial scripts (.dft), for tutorial videos made from the running application: a scene set before the
// recording starts, then beats - a line of narration each, and what is shown while it is spoken. The reader is here,
// with the player that acts a script out in the window - its pointer and keys given to the window as its own input,
// never the system's mouse and keyboard - while the recorder (app_record.h) films the window and names where each beat
// starts, so its narration can be laid under the film. The tutorial_run and ui_input tools play them; ui_input's steps
// are a script's steps.

#ifndef DF_APP_TUTORIAL_H
#define DF_APP_TUTORIAL_H

#include "app_commands.h"
#include "df_base.h"

#ifdef __cplusplus
extern "C"
{
#endif

struct df_view_state;

typedef enum df_tutorial_step_kind
{
	DF_TUTORIAL_STEP_CUE = 0,
	DF_TUTORIAL_STEP_WAIT,
	DF_TUTORIAL_STEP_SETTLE,
	DF_TUTORIAL_STEP_POINT,
	DF_TUTORIAL_STEP_HIDE,
	DF_TUTORIAL_STEP_CLICK,
	DF_TUTORIAL_STEP_DOUBLE_CLICK,
	DF_TUTORIAL_STEP_RIGHT_CLICK,
	DF_TUTORIAL_STEP_DRAG,
	DF_TUTORIAL_STEP_WHEEL,
	DF_TUTORIAL_STEP_TYPE,
	DF_TUTORIAL_STEP_TEXT,
	DF_TUTORIAL_STEP_KEY,
	DF_TUTORIAL_STEP_COMMAND,
	DF_TUTORIAL_STEP_OPEN,
	DF_TUTORIAL_STEP_SELECT,
	DF_TUTORIAL_STEP_TOOLTIPS,
	DF_TUTORIAL_STEP_LIST
} df_tutorial_step_kind;

typedef enum df_tutorial_anchor_kind
{
	DF_TUTORIAL_ANCHOR_ADDRESS = 0,
	DF_TUTORIAL_ANCHOR_SIDEBAR,
	DF_TUTORIAL_ANCHOR_TYPES,
	DF_TUTORIAL_ANCHOR_MAP,
	DF_TUTORIAL_ANCHOR_CALENDAR,
	DF_TUTORIAL_ANCHOR_MONTH,
	DF_TUTORIAL_ANCHOR_ITEMS,
	DF_TUTORIAL_ANCHOR_PREVIEW,
	DF_TUTORIAL_ANCHOR_VIEW,
	DF_TUTORIAL_ANCHOR_BUTTON,
	DF_TUTORIAL_ANCHOR_TILE,
	DF_TUTORIAL_ANCHOR_AT,
	DF_TUTORIAL_ANCHOR_PRESENTATION
} df_tutorial_anchor_kind;

typedef struct df_tutorial_anchor
{
	df_tutorial_anchor_kind kind;
	char name[DF_NAME_CAP];
	df_command command;
	int32_t year;
	int32_t month;
	double x;
	double y;
} df_tutorial_anchor;

typedef struct df_tutorial_step
{
	df_tutorial_step_kind kind;
	int32_t line;
	double seconds;
	char text[DF_PATH_CAP];
	df_tutorial_anchor anchor;
	df_command command;
	uint16_t key;  /* PF_KEY_* */
	uint16_t mods; /* PF_MOD_* */
	bool on;
	int32_t notches;
} df_tutorial_step;

typedef struct df_tutorial_beat
{
	char id[128];
	char narration[DF_MESSAGE_CAP];
	int32_t line;
	df_array steps; /* df_tutorial_step */
} df_tutorial_beat;

typedef struct df_tutorial_line_msg
{
	char text[DF_LINE_CAP];
} df_tutorial_line_msg;

typedef struct df_tutorial_script
{
	df_array scene;    /* df_tutorial_step */
	df_array beats;    /* df_tutorial_beat */
	df_array problems; /* df_tutorial_line_msg */
} df_tutorial_script;

void df_tutorial_script_init(df_tutorial_script* s);
void df_tutorial_script_free(df_tutorial_script* s);

/* Parses a .dft tutorial script. Caller initializes/frees out via df_tutorial_script_free. Any thread. */
df_tutorial_script df_parse_tutorial_script(dd_string text);

/* Returns the command for a script command name (short name or full agent name), or DF_CMD_NONE. Any thread. */
df_command df_tutorial_command(dd_string name);

typedef struct df_tutorial_cue
{
	char name[128];
	double seconds;
} df_tutorial_cue;

typedef struct df_tutorial_narration
{
	double seconds;
	df_array cues; /* df_tutorial_cue */
	bool measured;
} df_tutorial_narration;

void df_tutorial_narration_init(df_tutorial_narration* n);
void df_tutorial_narration_free(df_tutorial_narration* n);
bool df_tutorial_narration_cue(const df_tutorial_narration* n, dd_string name, double* out_seconds);

/* Writes narration without {cue} markers into out and returns a view of it. Any thread. */
dd_string df_tutorial_spoken_text(dd_string narration, dd_slice_u8 out);

/* Estimates narration duration and cue timestamps from spoken text. Caller frees with df_tutorial_narration_free. */
df_tutorial_narration df_estimate_tutorial_narration(dd_string narration);

/* Parses a .timing file ("length<TAB>..." and "cue<TAB>name<TAB>..."). Returns true if valid. */
bool df_parse_tutorial_timing(dd_string text, df_tutorial_narration* out);

typedef struct df_tutorial_beat_time
{
	char id[128];
	double seconds;
} df_tutorial_beat_time;

typedef struct df_tutorial_outcome
{
	bool ok;
	char summary[DF_LINE_CAP];
	int32_t missed;
	df_array beats; /* df_tutorial_beat_time */
	double film_seconds;
	char movie[DF_PATH_CAP];
	char markers[DF_PATH_CAP];
} df_tutorial_outcome;

void df_tutorial_outcome_init(df_tutorial_outcome* o);
void df_tutorial_outcome_free(df_tutorial_outcome* o);

typedef struct df_tutorial_options
{
	dd_string script;
	dd_string text;
	dd_string record;
	bool steps_only;
	dd_string (*refusal)(void* ctx, df_command cmd, dd_slice_u8 out);
	void* refusal_ctx;
	void (*said)(void* ctx, dd_string text);
	void* said_ctx;
	void (*finished)(void* ctx, const df_tutorial_outcome* outcome);
	void* finished_ctx;
} df_tutorial_options;

typedef struct df_tutorial_player df_tutorial_player;

/* Creates a player, which reads its script on DF_QUEUE_WORK and acts it out as it is ticked. It calls
   options->finished once for every player it returns - before it returns, where the script cannot be read - and never
   where it returns NULL, short of memory. UI thread. */
df_tutorial_player* df_tutorial_player_create(struct df_view_state* vs, const df_tutorial_options* options);

/* Destroys a tutorial player and frees its resources, without calling finished: cancel one still playing first. UI
   thread. */
void df_tutorial_player_destroy(df_tutorial_player* p);

/* Advances the tutorial player one tick. UI thread. */
void df_tutorial_player_tick(df_tutorial_player* p);

bool df_tutorial_player_shows_tooltips(const df_tutorial_player* p);
bool df_tutorial_player_is_finished(const df_tutorial_player* p);
/* Stops the player, which says why and calls finished, unless it has finished. UI thread. */
void df_tutorial_player_cancel(df_tutorial_player* p);

/* Whether any tutorial player is currently active (not finished). UI thread. */
bool df_tutorial_is_running(void);

/* Plays a tutorial as the one player, stopping one already playing; false, without calling finished, where it could
   not be made. UI thread. */
bool df_tutorial_start(const df_tutorial_options* options);
/* Stops and destroys the tutorial playing, if one is: an agent's cancel, and the close, which must stop it while the
   window and the view state it reports on still stand. UI thread. */
void df_tutorial_cancel(void);
/* Ticks the tutorial playing, destroying it once it has finished. UI thread. */
void df_tutorial_tick(void);

#ifdef __cplusplus
}
#endif

#endif
