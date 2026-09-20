// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Generates the "Formats and Codecs" wiki page from the live file type and codec tables
// the application dispatches on, for the generate_docs agent tool.

#ifndef DF_APP_GEN_DOCS_H
#define DF_APP_GEN_DOCS_H

#include "df_base.h"

#ifdef __cplusplus
extern "C"
{
#endif

typedef void df_docs_print_fn(void* ctx, dd_string line);

/* Generates Formats-and-Codecs.md in output_folder (or the running executable's folder when empty),
   preserving any hand-written narrative outside the gen-docs:begin / gen-docs:end markers.
   Calls print(ctx, line) for progress and errors when print is non-NULL. It writes one page, briefly, so it takes no
   cancel token.
   Returns 0 on success, 1 on error. Any thread. */
int32_t df_generate_wiki_docs(dd_string output_folder, df_docs_print_fn* print, void* ctx);

#ifdef __cplusplus
}
#endif

#endif
