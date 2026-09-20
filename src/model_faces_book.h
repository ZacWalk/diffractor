// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Named people and the user's per-face decisions, independent of resemblance or the scan cache.
// Held in memory, written through to the face database and backed up as CSV. Owned by docs/faces.md#6-the-face-book.

#ifndef DF_MODEL_FACES_BOOK_H
#define DF_MODEL_FACES_BOOK_H

#include "df_base.h"
#include "libdesktop/sys/sync.h"
#include "model_faces.h"
#include "util_interfaces.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* Exact portable identity, never a similarity comparison. A different model describes a different space. */
typedef struct df_face_signature
{
	uint32_t model;
	df_faces_hash hash;
} df_face_signature;

/* Whether s has a non-zero model and a positive, finite scale (including subnormals). Reads s. Any thread. */
bool df_face_signature_valid(const df_face_signature* s);

/* Three-way comparison of two signatures: model, signed hash values, then scale bits. Reads a and b. Any thread. */
int32_t df_face_signature_cmp(const df_face_signature* a, const df_face_signature* b);

/* Whether two signatures are bit-for-bit identical. Reads a and b. Any thread. */
bool df_face_signature_eq(const df_face_signature* a, const df_face_signature* b);

/* docs/faces.md#62-marks: whether a face is shown for review, hidden from it, or not a face at all - hidden too,
   and left out of every count of faces. The face database and the CSV keep these numbers, and of two marks the
   greater is the stronger. */
typedef enum df_face_visibility
{
	DF_FACE_VISIBILITY_VISIBLE = 0,
	DF_FACE_VISIBILITY_HIDDEN = 1,
	DF_FACE_VISIBILITY_NOT_A_FACE = 2
} df_face_visibility;

/* One face the book has a mark for, found again by where it is on its picture. */
typedef struct df_face_mark
{
	/* Fractions of the upright picture: the found face's box, or a named region's area. */
	df_rectd box;
	/* Its place in its picture's stable order, which decides between boxes that overlap alike. */
	int32_t position;
	uint32_t person; /* Confirmed person, or 0 for unknown. */
	df_face_visibility visibility;
	df_array rejected; /* uint32_t: sorted, unique person IDs. Never contains person. */
	bool has_signature;
	df_face_signature signature; /* Only on a picture mark, linking it to its portable decision. */
} df_face_mark;

typedef struct df_face_mark_view
{
	const df_face_mark* p;
	size_t len;
} df_face_mark_view;

typedef struct df_rectd_view
{
	const df_rectd* p;
	size_t len;
} df_rectd_view;

/* Initializes an empty mark (visible, person 0, empty rejected array). Writes m. */
void df_face_mark_init(df_face_mark* m);
/* Frees m->rejected and zeroes m. Writes m. */
void df_face_mark_free(df_face_mark* m);
/* Deep-copies src into an initialized dst. Returns DD_NO_MEMORY on allocation failure, leaving dst unchanged. */
dd_status df_face_mark_copy(df_face_mark* dst, const df_face_mark* src);
/* Exact equality of two marks. Reads a and b. */
bool df_face_mark_eq(const df_face_mark* a, const df_face_mark* b);

/* Hidden from review, as a face marked not a face is too. Reads m. */
static inline bool df_face_mark_is_hidden(const df_face_mark* m)
{
	return m->visibility != DF_FACE_VISIBILITY_VISIBLE;
}

typedef struct df_kept_person
{
	uint32_t id;
	dd_string name; /* interned */
} df_kept_person;

typedef struct df_face_alias
{
	dd_string name;  /* interned */
	uint32_t person; /* 0 in df_book_write means remove alias */
} df_face_alias;

/* Immutable snapshot of named people and former names, shared between threads via df_shared. */
typedef struct df_roster
{
	df_shared shared; /* kind DF_SHARED_FACE_ROSTER */
	/* IDs are stable across edits, but not across loading a different book. */
	uint64_t loaded_at;
	df_array people;  /* df_kept_person, ordered by stable ID */
	df_array aliases; /* df_face_alias, ordered case-insensitively by name (txt_icmp) */
} df_roster;

/* Retains r (or passes NULL through). Any thread. */
const df_roster* df_roster_retain(const df_roster* r);
/* Releases r (NULL is ignored). Any thread. */
void df_roster_release(const df_roster* r);

/* Finds person by stable ID, or NULL. Returned pointer lives as long as r is retained. Any thread. */
const df_kept_person* df_roster_person(const df_roster* r, uint32_t id);

/* Resolves a former name to the kept spelling; every other name is returned unchanged. Returned view lives as long
   as r is retained (for kept names, process lifetime as interned). Any thread. */
dd_string df_roster_canonical_name(const df_roster* r, dd_string name);

/* Finds the person kept under name (including a former name), without regard to case, or NULL. Returned pointer lives
   as long as r is retained. Any thread. */
const df_kept_person* df_roster_named(const df_roster* r, dd_string name);

/* A face the user acts on: its picture, and where it is on it. */
typedef struct df_face_ref
{
	dd_string path; /* interned */
	df_rectd box;
	int32_t position;
	bool has_signature;
	df_face_signature signature;
} df_face_ref;

typedef struct df_picture_marks
{
	dd_string path; /* interned */
	df_array marks; /* df_face_mark */
} df_picture_marks;

typedef struct df_signature_mark_entry
{
	df_face_signature key;
	bool has_mark; /* false in df_book_write means remove key (Undo) */
	df_face_mark mark;
} df_signature_mark_entry;

/* What one change wrote: the rows it touched as they now stand, for the face database. */
typedef struct df_book_write
{
	/* The book's generation once the change was made, so a write of the whole book can tell which changes it
	   already holds. Zero for a write made outside the book. */
	uint64_t generation;
	/* Only an explicit request to forget the book clears it, and a write of the whole book, which replaces what
	   the file held. */
	bool clear;
	df_array people;         /* df_kept_person */
	df_array people_removed; /* uint32_t */
	df_array aliases;        /* df_face_alias: set owner, or remove for person 0 */
	/* Each picture's marks, all of them, as they now stand; empty marks array removes the picture's. */
	df_array pictures;   /* df_picture_marks */
	df_array signatures; /* df_signature_mark_entry: has_mark == false removes the key (Undo) */
} df_book_write;

void df_book_write_init(df_book_write* w);
void df_book_write_free(df_book_write* w);
bool df_book_write_empty(const df_book_write* w);
dd_status df_book_write_copy(df_book_write* dst, const df_book_write* src);

typedef struct df_book_edit
{
	uint64_t generation;
	const df_roster* before; /* retained */
	const df_roster* after;  /* retained */
	df_book_write reverse;
} df_book_edit;

void df_book_edit_init(df_book_edit* e);
void df_book_edit_free(df_book_edit* e);

typedef enum df_face_action
{
	DF_FACE_ACTION_ASSIGN = 0,
	DF_FACE_ACTION_REJECT,
	DF_FACE_ACTION_HIDE,
	/* docs/faces.md#62-marks: hidden, and not a face at all. */
	DF_FACE_ACTION_NOT_A_FACE,
	DF_FACE_ACTION_UNHIDE,
	DF_FACE_ACTION_UNASSIGN
} df_face_action;

typedef struct df_placement_batch
{
	/* For assignment/rejection, either an existing ID or a name to resolve or create. */
	uint32_t person;
	dd_string name;
	df_array faces; /* df_face_ref */
} df_placement_batch;

typedef struct df_placement_batch_view
{
	const df_placement_batch* p;
	size_t len;
} df_placement_batch_view;

typedef struct df_placed_faces
{
	df_book_edit edit;
	df_array people; /* uint32_t */
} df_placed_faces;

void df_placed_faces_init(df_placed_faces* p);
void df_placed_faces_free(df_placed_faces* p);

/* What reading a CSV file into the book did. */
typedef struct df_face_import_result
{
	bool ok;
	char error[DF_LINE_CAP];
	size_t people_added;
	size_t people_joined;
	size_t faces;
} df_face_import_result;

typedef struct df_face_binding
{
	df_face_ref ref;
	df_face_mark was;
} df_face_binding;

typedef struct df_face_binding_view
{
	const df_face_binding* p;
	size_t len;
} df_face_binding_view;

typedef struct df_file_move
{
	dd_string from;
	dd_string to;
} df_file_move;

typedef struct df_file_move_view
{
	const df_file_move* p;
	size_t len;
} df_file_move_view;

/* Persistence callback. Takes ownership of write's contents and must call df_book_write_free(write). */
typedef void df_book_persist_fn(void* ctx, df_book_write* write);

/* The face book. Changed on the UI thread, and as Diffractor moves and changes pictures, and read on any: each change
   replaces the roster whole and a picture's marks under a lock held only to copy or replace them, then hands what it
   wrote to the face database. */
typedef struct df_face_book
{
	sys_mutex rw;
	const df_roster* roster;  /* retained */
	df_array marks;           /* df_picture_marks */
	df_hash marks_by_path;    /* df_item_key(path) -> index in marks */
	df_array signatures;      /* df_signature_mark_entry, sorted by key */
	df_array unsigned_counts; /* df_picture_unsigned { dd_string path; size_t count; } */
	df_hash unsigned_by_path; /* df_item_key(path) -> index in unsigned_counts */
	size_t unportable;
	uint64_t next_id;
	uint64_t generation;
	uint32_t read_only; /* accessed atomically */
	df_book_persist_fn* persist;
	void* persist_ctx;
	df_array pending; /* df_book_write */
	bool publishing;
} df_face_book;

/* Initializes an empty face book with an empty roster. Writes book. */
void df_face_book_init(df_face_book* book);
/* Frees all resources owned by book. Writes book. */
void df_face_book_free(df_face_book* book);

/* Where each change is written. Unset, the book is kept in memory alone, as a test's is. Writes book. */
void df_face_book_persist_to(df_face_book* book, df_book_persist_fn* persist, void* ctx);

/* Fills the book from the face database, replacing what it held, and writes nothing. When it succeeds it takes
   people, aliases, marks and signatures, leaving the passed arrays empty; when it fails they are still the caller's to
   free. Any thread (typically DF_QUEUE_DATABASE). */
dd_status df_face_book_load(df_face_book* book, df_array* people, df_array* aliases, df_array* marks,
                            df_array* signatures);

/* Read-only, every change is refused and nothing is written; load still fills the book. Any thread. */
void df_face_book_set_read_only(df_face_book* book, bool read_only);
bool df_face_book_is_read_only(const df_face_book* book);

/* The whole book as one write that replaces what the face database held, tagged with the generation it stands at:
   what a failed write is followed by. Caller initializes and frees out. Any thread. */
dd_status df_face_book_whole(df_face_book* book, df_book_write* out);

/* Moves with every change, so work begun before one can tell it is stale. Any thread. */
uint64_t df_face_book_generation(df_face_book* book);

/* Returns a retained reference to the current roster. Caller releases with df_roster_release. Any thread. */
const df_roster* df_face_book_people(df_face_book* book);

/* Copies the effective marks (projected with exact signatures) for path into out_marks (initialized df_array of
   df_face_mark). Caller frees out_marks. Any thread. */
dd_status df_face_book_marks(df_face_book* book, dd_string path, df_array* out_marks);

/* Copies all pictures' effective marks into out_pictures (initialized df_array of df_picture_marks). Caller frees.
   Any thread. */
dd_status df_face_book_all_marks(df_face_book* book, df_array* out_pictures);

/* Copies all signature marks into out_signatures (initialized df_array of df_signature_mark_entry). Caller frees.
   Any thread. */
dd_status df_face_book_all_signatures(df_face_book* book, df_array* out_signatures);

/* Looks up a single signature mark. If found, copies into *out (caller initializes/frees out) and returns true.
   Any thread. */
bool df_face_book_signature_mark(df_face_book* book, const df_face_signature* key, df_face_mark* out);

size_t df_face_book_unportable_count(df_face_book* book);
size_t df_face_book_mark_count(df_face_book* book);

/* Pair each matched legacy mark, exactly as stored, with its signed scanned ref. Never guesses on conflict. */
bool df_face_book_bind_signatures(df_face_book* book, df_face_binding_view bindings, uint64_t expected_generation);

uint32_t df_face_book_create(df_face_book* book, dd_string name);

/* docs/faces.md#61-named-people: keep_former_name keeps the old name as a former name, as Combine does, so the
   pictures that still name them by it go on listing them as one person. */
bool df_face_book_rename(df_face_book* book, uint32_t person, dd_string name, bool keep_former_name);

/* Either name may be known only from files. The caller verifies both belonged to the selected overview.
   On true, fills out_edit (caller initializes/frees). */
bool df_face_book_combine(df_face_book* book, dd_string from, dd_string into, uint64_t expected_generation,
                          df_book_edit* out_edit);

/* Applies action to batches. On true, fills out_placed (caller initializes/frees). */
bool df_face_book_place(df_face_book* book, df_placement_batch_view batches, df_face_action action,
                        uint64_t expected_generation, df_placed_faces* out_placed);

bool df_face_book_can_undo(df_face_book* book, const df_book_edit* edit);
bool df_face_book_undo(df_face_book* book, const df_book_edit* edit);

/* docs/faces.md#62-marks: pictures renamed or moved take their marks with them, all moved together, so two that
   swapped names keep their own; a picture moved onto another's path takes its place. */
void df_face_book_moved_files(df_face_book* book, df_file_move_view files);
/* Folders renamed or moved: the marks of every picture in each, at any depth, go with it. */
void df_face_book_moved_folders(df_face_book* book, df_folder_move_view folders);
/* A picture turned by its declared orientation alone, its pixels unchanged: its marks turn with it. */
void df_face_book_turned(df_face_book* book, dd_string path, dd_orientation from, dd_orientation to);
/* A picture read again after its pixels changed - turned, cropped or straightened - by the model that read it
   before: each mark goes to the face found again that resembles its own as only that face can. */
void df_face_book_follow(df_face_book* book, dd_string path, df_faces_found_face_view before,
                         df_faces_found_face_view after, uint32_t model);
/* Forget only the decisions covered by the user's confirmation. */
bool df_face_book_clear(df_face_book* book, uint64_t expected_generation);

/* docs/faces.md#65-saving-and-moving-the-face-book: the book as one UTF-8 CSV file in out_bytes (initialized df_array
   of uint8_t), and one read back into it, joining what it already holds. unportable may be NULL. */
dd_status df_face_book_to_csv(df_face_book* book, df_array* out_bytes, size_t* out_unportable);
df_face_import_result df_face_book_import_csv(df_face_book* book, dd_string csv);

/* The mark among marks for the face at box, its place in the stable order position: the one that overlaps it most,
   as a named region is matched with a face. Returns pointer into marks, or NULL. */
const df_face_mark* df_faces_find_mark(df_face_mark_view marks, df_rectd box, int32_t position);

/* Each mark's face among a picture's faces, by index into boxes - the faces in their stable order - or -1: each
   matched once, the largest overlap first, as find_mark finds one. Fills out_indices (initialized df_array of
   int32_t). */
dd_status df_faces_match_marks(df_face_mark_view marks, df_rectd_view boxes, df_array* out_indices);

#ifdef __cplusplus
}
#endif

#endif
