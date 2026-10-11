// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Resolve file and book evidence per face, compare the unassigned faces with named people, and order Unknown.
// This pass never writes identity, training data or visibility. Owned by docs/faces.md#7-recognizing-people.

#ifndef DF_MODEL_FACES_GROUPS_H
#define DF_MODEL_FACES_GROUPS_H

#include "df_base.h"
#include "model_faces.h"
#include "model_faces_book.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

struct df_face_store;

static const float DF_NOT_COMPARED = -2.0f;

typedef enum df_member_kind
{
	DF_MEMBER_UNKNOWN = 0,
	DF_MEMBER_CONFIRMED,
	DF_MEMBER_NAMED,
	DF_MEMBER_SUGGESTED
} df_member_kind;

static inline bool df_member_is_held(df_member_kind kind)
{
	return kind == DF_MEMBER_CONFIRMED || kind == DF_MEMBER_NAMED;
}

/* docs/faces.md#72-suggestions: a face a person's suggestions are compared with - one of theirs, or one ruled out
   for them - and how clear it is, which decides between faces when there are too many to keep. */
typedef struct df_face_exemplar
{
	/* UINT32_MAX for a portable sample with no picture here. */
	uint32_t face;
	df_faces_hash hash;
	double quality;
} df_face_exemplar;

typedef struct df_person_member
{
	uint32_t face;
	float score;
	df_member_kind kind;
} df_person_member;

typedef struct df_face_person
{
	/* The book's stable ID, or 0 for a person known only from files. */
	uint32_t id;
	dd_string name; /* interned */
	/* Each section best match first. A suggestion never feeds back into comparisons. */
	df_array confirmed; /* df_person_member */
	df_array suggested; /* df_person_member */
	df_array samples;   /* uint32_t */
	/* The pictures holding their confirmed or named faces, and those holding a face suggested for them too. */
	uint32_t confirmed_pictures;
	uint32_t pictures;
	/* docs/faces.md#72-suggestions: the bounded profile their suggestions were compared with, and the faces ruled
	   out for them, which naming a face ranks people by too (docs/faces.md#95-naming-a-face). */
	df_array positive; /* df_face_exemplar */
	df_array negative; /* df_face_exemplar */
} df_face_person;

typedef struct df_picture_evidence
{
	df_array regions; /* df_faces_named_region */
	int32_t year;
	/* Also includes names with no associated face region. */
	dd_string names; /* interned */
	/* When it was taken, which Unknown's review order is by (docs/faces.md#91-people); 0 where not known. */
	int64_t taken;
} df_picture_evidence;

void df_picture_evidence_init(df_picture_evidence* ev);
void df_picture_evidence_free(df_picture_evidence* ev);

typedef struct df_picture_person
{
	uint32_t person; /* Index into df_overview::people. */
	bool confirmed;
} df_picture_person;

typedef struct df_face_membership
{
	uint32_t face;
	uint32_t person;
	uint32_t offset;
	bool confirmed;
} df_face_membership;

typedef struct df_face_ruled_out
{
	uint32_t face;
	df_array person_ids; /* uint32_t, sorted */
} df_face_ruled_out;

/* One picture and where its people start in df_overview::people_in_pictures; they end where the next entry's start. */
typedef struct df_picture_people_entry
{
	uint64_t key; /* df_item_key of path */
	df_interned path;
	uint32_t first;
} df_picture_people_entry;

/* A person seen in a picture, before df_overview_set_picture_people gathers them. */
typedef struct df_picture_person_fact
{
	uint64_t key; /* df_item_key of path */
	df_interned path;
	uint32_t person;
	bool confirmed;
} df_picture_person_fact;

/* The people of one picture, in df_overview::people order. Valid while the overview is retained. */
typedef struct df_picture_people
{
	const df_picture_person* p;
	size_t count;
} df_picture_people;

typedef struct df_contradicted_entry
{
	dd_string path; /* interned */
	df_array names; /* dd_string (interned) */
} df_contradicted_entry;

typedef struct df_count_adjustment
{
	dd_string name; /* interned */
	int32_t delta;
} df_count_adjustment;

/* Published whole as an immutable df_shared block. Unknown contains visible faces with neither an identity nor a
   current offer. */
typedef struct df_overview
{
	df_shared shared;                  /* kind DF_SHARED_FACE_OVERVIEW */
	const struct df_face_store* store; /* retained */
	uint64_t generation;
	uint64_t book_generation;
	const df_roster* roster; /* retained */
	df_array people;         /* df_face_person */
	/* Each in ascending face ID order for cheap visibility checks on a photograph. Hidden holds every face hidden
	   from review, those marked not a face among them; not_faces holds those alone, which are no faces at all
	   (docs/faces.md#62-marks). */
	df_array unknown;   /* uint32_t */
	df_array hidden;    /* uint32_t */
	df_array not_faces; /* uint32_t */
	/* docs/faces.md#91-people: the same Unknown faces in review order - runs of faces that look alike, the largest
	   first, then single faces, then from unclear_from the small or unclear ones, then those very like a face
	   marked not a face - with each run's length. */
	df_array unknown_by_similarity; /* uint32_t */
	df_array unknown_runs;          /* uint32_t */
	size_t unclear_from;
	/* The faces of Unknown very like one marked not a face, in ascending face ID order. */
	df_array probably_not_faces; /* uint32_t */

	df_array members;   /* df_face_membership, in face order */
	df_array ruled_out; /* df_face_ruled_out */
	df_hash ruled_out_by_face;
	df_array picture_people;     /* df_picture_people_entry, in key order */
	df_array people_in_pictures; /* df_picture_person */
	df_array contradicted;       /* df_contradicted_entry */
	df_hash contradicted_by_path;
	df_array count_adjustments; /* df_count_adjustment */
	df_hash count_adjustments_by_name;
} df_overview;

/* Retains o (or passes NULL through). Any thread. */
const df_overview* df_overview_retain(const df_overview* o);
/* Releases o (NULL is ignored). Any thread. */
void df_overview_release(const df_overview* o);
/* Allocates an empty overview with its release destructor for tests. */
df_overview* df_overview_create_for_test(void);

static inline const df_array* df_overview_unknown_for_review(const df_overview* o)
{
	return o->unknown_by_similarity.count == 0 ? &o->unknown : &o->unknown_by_similarity;
}

bool df_overview_is_not_a_face(const df_overview* o, uint32_t face);
bool df_overview_is_probably_not_a_face(const df_overview* o, uint32_t face);
const df_face_membership* df_overview_find_membership(const df_overview* o, uint32_t face);
const df_array* df_overview_find_ruled_out(const df_overview* o, uint32_t face);
df_picture_people df_overview_find_picture_people(const df_overview* o, dd_string path);
df_picture_people df_overview_picture_people_at(const df_overview* o, size_t entry);
/* Sorts facts (df_picture_person_fact) and replaces o's picture people with them. A person both confirmed and suggested
   in a picture is confirmed. DD_NO_MEMORY, with no picture people, when refused. */
dd_status df_overview_set_picture_people(df_overview* o, df_array* facts);
bool df_overview_file_name_contradicted(const df_overview* o, dd_string path, dd_string name);

/* docs/faces.md#95-naming-a-face: a person naming faces offers at a press, with their likeness to the faces. */
typedef struct df_likely_person
{
	dd_string name; /* interned */
	float score;
} df_likely_person;

typedef void df_faces_regions_fn(void* ctx, dd_string path, df_picture_evidence* out);
typedef bool df_faces_cancel_fn(void* ctx);
typedef void df_faces_parallel_task_fn(void* task_ctx, size_t begin, size_t end);
typedef void df_faces_parallel_fn(void* ctx, size_t count, df_faces_parallel_task_fn* body, void* task_ctx);

/* The people, unknown and hidden faces, from the store and the face book as they stand. cancel answers true once
   the pass is no longer wanted. Returns a retained df_overview (refs 1), or NULL if cancelled or on allocation failure.
   Caller releases with df_overview_release. Any thread (typically DF_QUEUE_FACES_OVERVIEW). */
const df_overview* df_faces_make_overview(const struct df_face_store* store, df_faces_regions_fn* regions,
                                          void* regions_ctx, df_face_book* book, df_faces_cancel_fn* cancel,
                                          void* cancel_ctx, const df_faces_tuning* t, df_faces_parallel_fn* parallel,
                                          void* parallel_ctx);

/* Whom faces of the overview's store most likely are: the person they resemble most on average, at least similar, and
   up to two more Diffractor cannot tell from them - within margin - the most alike first. Fills out_likely (initialized
   df_array of df_likely_person). Any thread. */
dd_status df_faces_likely_people(const df_overview* o, dd_view_u32 faces, dd_view_string leave_out,
                                 const df_faces_tuning* t, df_array* out_likely);

#ifdef __cplusplus
}
#endif

#endif
