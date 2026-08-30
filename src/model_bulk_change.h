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
// change replaces it or Diffractor closes. Owned by docs/design.md#undoing-a-bulk-change.

#pragma once

#include "model.h"

// One item of a bulk change: where it is, what was written to it, and what puts it back. The edits are shared, as
// most of a change's items are given the same ones.
struct bulk_change_item
{
	core::file_path path;
	std::shared_ptr<const metadata_edits> written;
	std::shared_ptr<const metadata_edits> undo;
};

// A bulk change: what it did, as the session's recent changes name it, the view whose result shows it, and its items in
// the order it writes them.
struct bulk_change
{
	// Which change this is among those made this session; a copy cut or moved keeps it.
	uint64_t id = 0;
	icon_index icon = icon_index::none;
	std::string what;
	view_type view = view_type::tags;
	std::vector<bulk_change_item> items;
};

// Whether an item's metadata holds what an edit leaves: every tag it adds and none it takes off - a tag it takes off
// and adds again, a change of case, counting as added - and the rating, label and place it sets, or no coordinate where
// it takes one out. An edit of anything else cannot be told from a change made since, so it answers false, and its item
// is skipped rather than written over unseen. Tags are compared as same_tag compares them.
bool holds_written(const metadata_edits& edits, const prop::item_metadata& md);

// What an item holds now, read from its file and sidecar rather than the index, which a change made outside
// Diffractor can leave behind. Null where it cannot be read, as for a file gone since.
prop::item_metadata_ptr read_current_metadata(files& ff, core::file_path path, std::string_view xmp_name);

// The batch write of a bulk change, or of its undo: each item is given its edit only where, read again just before,
// it still holds what the other edit leaves - what was reviewed, or what the change wrote - and is skipped otherwise.
batch_edit_spec bulk_change_write(const bulk_change_ptr& change, bool undo);

// The change cut to the items in `kept`, in its own order; null where none is left.
bulk_change_ptr bulk_change_of(const bulk_change& change, const std::vector<core::file_path>& kept);

// Where items renamed or moved went, by where they were.
using moved_paths = core::hash_map<core::file_path, core::file_path, core::ihash, core::ieq>;

// The change with its items renamed or moved since following them.
bulk_change_ptr bulk_change_moved(const bulk_change& change, const moved_paths& moved_to);
