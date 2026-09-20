// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Initialize and release media-shell results shared by the platform backends.

#include "platform_media_shell.h"

#include <string.h>

void df_portable_copy_result_init(df_portable_copy_result* r)
{
	memset(r, 0, sizeof *r);
	df_array_init(&r->copied, sizeof(dd_string));
	df_array_init(&r->unreadable, sizeof(df_portable_unreadable));
	r->stopped.code = DF_FILE_OP_OK;
}

void df_portable_copy_result_free(df_portable_copy_result* r)
{
	df_array_free(&r->copied);
	df_array_free(&r->unreadable);
}

void df_shell_metadata_result_init(df_shell_metadata_result* r)
{
	memset(r, 0, sizeof *r);
	df_array_init(&r->authors, sizeof(dd_string));
	df_array_init(&r->tags, sizeof(dd_string));
}

void df_shell_metadata_result_free(df_shell_metadata_result* r)
{
	df_array_free(&r->authors);
	df_array_free(&r->tags);
}

void df_shell_properties_init(df_shell_properties* p)
{
	memset(p, 0, sizeof *p);
	df_array_init(&p->keywords, sizeof(dd_string));
	df_array_init(&p->thumbnail, sizeof(uint8_t));
}

void df_shell_properties_free(df_shell_properties* p)
{
	df_array_free(&p->keywords);
	df_array_free(&p->thumbnail);
}

void df_bgra_pixels_init(df_bgra_pixels* p)
{
	memset(p, 0, sizeof *p);
	df_array_init(&p->pixels, sizeof(uint8_t));
}

void df_bgra_pixels_free(df_bgra_pixels* p)
{
	df_array_free(&p->pixels);
}
