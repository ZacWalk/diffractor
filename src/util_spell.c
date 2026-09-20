// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Spell checking integration over libdesktop's system spell checker (pf_spell_*).

#include "util_spell.h"

#include "libdesktop/platform/shell.h"
#include "libdesktop/platform/system.h"

typedef struct df_spell_state
{
	pf_spell handle;
	bool tried_open;
	char language[64];
} df_spell_state;

static df_spell_state state;

dd_status df_spell_open(dd_string language)
{
	state.tried_open = true;
	(void)df_text_copy(dd_slice_of(state.language, sizeof state.language), language);

	if ((pf_capabilities() & PF_CAP_SPELLING) == 0u)
	{
		state.handle.native = 0;
		return DD_UNSUPPORTED;
	}

	pf_spell opened = {0};
	const dd_status st = pf_spell_open(language, &opened);
	if (st == DD_OK)
	{
		state.handle = opened;
	}
	else
	{
		state.handle.native = 0;
	}
	return st;
}

void df_spell_lazy_load(void)
{
	if (!state.tried_open)
	{
		(void)df_spell_open(df_string_empty());
	}
}

bool df_spell_is_ready(void)
{
	return state.handle.native != 0;
}

dd_string df_spell_language(void)
{
	return df_text_of(dd_view_of(state.language, sizeof state.language));
}

bool df_spell_check(dd_string word)
{
	if (word.len == 0)
	{
		return true;
	}
	if (state.handle.native == 0)
	{
		return true;
	}
	return pf_spell_check(state.handle, word);
}

dd_status df_spell_suggest(dd_string word, dd_slice_u8 storage, dd_slice_string out, size_t* count)
{
	LD_CHECK(count != NULL);
	*count = 0;
	if (word.len == 0 || state.handle.native == 0)
	{
		return DD_OK;
	}
	return pf_spell_suggest(state.handle, word, storage, out, count);
}

dd_status df_spell_add(dd_string word)
{
	if (word.len == 0 || state.handle.native == 0)
	{
		return DD_OK;
	}
	return pf_spell_add(state.handle, word);
}

void df_spell_reset(void)
{
	memset(&state, 0, sizeof state);
}
