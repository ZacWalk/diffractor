// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: A bulk change - one reviewed edit written across many items, as a tag renamed or removed across the
// collection is - kept as Undo needs it: exactly the items it wrote, each with the edit it was given and the edit that
// puts it back. Each item is read again just before either is written, and one that no longer holds what the other
// edit leaves - changed since - is skipped and listed rather than written over. The record lasts until the next bulk
// change replaces it or Diffractor closes. Owned by docs/product.md#undoing-a-bulk-change.

#ifndef DF_MODEL_BULK_CHANGE_H
#define DF_MODEL_BULK_CHANGE_H

#include "df_base.h"
#include "files.h"
#include "model.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* Immutable refcounted metadata_edits shared across bulk_change_items. */
typedef struct df_shared_metadata_edits
{
	df_shared shared; /* kind DF_SHARED_METADATA_EDITS */
	df_metadata_edits edits;
} df_shared_metadata_edits;

/* Allocates a df_shared_metadata_edits copying edits (refs 1). Returns NULL on allocation failure. Any thread. */
df_shared_metadata_edits* df_shared_metadata_edits_make(const df_metadata_edits* edits);
const df_shared_metadata_edits* df_shared_metadata_edits_retain(const df_shared_metadata_edits* e);
void df_shared_metadata_edits_release(const df_shared_metadata_edits* e);

/* One item of a bulk change: where it is, what was written to it, and what puts it back. */
typedef struct df_bulk_change_item
{
	dd_string path;                          /* interned */
	const df_shared_metadata_edits* written; /* retained */
	const df_shared_metadata_edits* undo;    /* retained */
} df_bulk_change_item;

/* A bulk change: what it did, as the session's recent changes name it, the view whose result shows it, and its items in
   the order it writes them. Immutable once shared. */
typedef struct df_bulk_change
{
	df_shared shared; /* kind DF_SHARED_BULK_CHANGE */
	uint64_t id;
	df_icon icon;
	char what[DF_LINE_CAP];
	df_view_type view;
	df_array items; /* df_bulk_change_item */
} df_bulk_change;

/* Allocates an empty df_bulk_change (refs 1). Returns NULL on allocation failure. UI thread. */
df_bulk_change* df_bulk_change_make(df_icon icon, dd_string what, df_view_type view);
const df_bulk_change* df_bulk_change_retain(const df_bulk_change* change);
void df_bulk_change_release(const df_bulk_change* change);

/* Appends one item to change before it is shared, retaining written and undo. */
dd_status df_bulk_change_add_item(df_bulk_change* change, dd_string path, const df_shared_metadata_edits* written,
                                  const df_shared_metadata_edits* undo);

/* Whether an item's metadata holds what an edit leaves: every tag it adds and none it takes off - a tag it takes off
   and adds again, a change of case, counting as added - and the rating, label and place it sets, or no coordinate where
   it takes one out. An edit of anything else cannot be told from a change made since, so it answers false, and its item
   is skipped rather than written over unseen. Tags are compared as df_same_tag compares them. */
bool df_holds_written(const df_metadata_edits* edits, const df_item_metadata* md);

/* What an item holds now, read from its file and sidecar rather than the index, which a change made outside
   Diffractor can leave behind. Returns false where it cannot be read, as for a file gone since. */
bool df_read_current_metadata(df_files* ff, dd_string path, dd_string xmp_name, df_item_metadata* out_md);

/* The batch write of a bulk change, or of its undo: each item is given its edit only where, read again just before,
   it still holds what the other edit leaves - what was reviewed, or what the change wrote - and is skipped otherwise.
   Caller must call df_bulk_change_write_free(&spec) once the batch write completes (or is discarded). */
df_batch_edit_spec df_bulk_change_write(const df_bulk_change* change, bool undo);
void df_bulk_change_write_free(df_batch_edit_spec* spec);

/* The change cut to the items in kept, in its own order; returns NULL where none is left or on failure.
   Caller releases with df_bulk_change_release. */
const df_bulk_change* df_bulk_change_of(const df_bulk_change* change, dd_view_string kept);

/* The change with its items renamed or moved since following them. Caller releases with df_bulk_change_release. */
const df_bulk_change* df_bulk_change_moved(const df_bulk_change* change, dd_view_string from_paths,
                                           dd_view_string to_paths);

#ifdef __cplusplus
}
#endif

#endif
