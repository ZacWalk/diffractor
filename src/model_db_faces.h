// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The face database - the face book's own SQLite file, kept apart from the index's cache because what it
// holds is the user's and nothing rebuilds it: resetting the index or deleting what face search found leaves it alone.
// Used on the database queue's thread (DF_QUEUE_DATABASE, df_async.h). Owned by docs/faces.md#64-the-face-database.

#ifndef DF_MODEL_DB_FACES_H
#define DF_MODEL_DB_FACES_H

#include "df_base.h"
#include "model_faces_book.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

struct sqlite3;

static const dd_string DF_FACE_DATABASE_FILE_NAME = DD_STR("diffractor-people.db");

/* Only one Diffractor process writes the file: docs/faces.md#64-the-face-database. Another reads it. */
typedef enum df_face_db_access
{
	DF_FACE_DB_WRITE = 0,
	DF_FACE_DB_READ = 1
} df_face_db_access;

typedef struct df_face_database
{
	struct sqlite3* db;
	dd_string path; /* interned */
	bool read_only;
	/* What PRAGMA data_version answered when this connection last read the file, which moves when another connection
	   commits a change. */
	int64_t data_version;
} df_face_database;

/* Initializes an unopened face database struct. Any thread. */
void df_face_database_init(df_face_database* self);

/* Initialize an empty file, or open a supported schema. Refuse incompatible files without modifying them. Read
   alone, an empty or older file is not initialized or brought up to date, and refused.
   Runs on DF_QUEUE_DATABASE. */
bool df_face_database_open(df_face_database* self, dd_string path, df_face_db_access mode);

/* Closes the SQLite connection if open and resets state. Runs on DF_QUEUE_DATABASE. */
void df_face_database_close(df_face_database* self);

static inline bool df_face_database_is_open(const df_face_database* self)
{
	return self->db != NULL;
}

static inline bool df_face_database_is_read_only(const df_face_database* self)
{
	return self->read_only;
}

static inline dd_string df_face_database_path(const df_face_database* self)
{
	return self->path;
}

/* Everything the file holds, into book. Updates self->data_version. Runs on DF_QUEUE_DATABASE. */
bool df_face_database_load(df_face_database* self, df_face_book* book);

/* Whether another connection has committed a change since this one last loaded the file.
   Runs on DF_QUEUE_DATABASE. */
bool df_face_database_changed_elsewhere(const df_face_database* self);

/* One change, in one transaction. What a change deletes is overwritten, and a change that leaves the book empty -
   the user asking to forget it - is followed by compacting the file, so nothing forgotten stays readable in it.
   Runs on DF_QUEUE_DATABASE. */
bool df_face_database_write(const df_face_database* self, const df_book_write* write);

#ifdef __cplusplus
}
#endif

#endif
