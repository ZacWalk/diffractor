// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Face search - the face store that keeps every picture's faces in memory, the scan that reads the
// collection's pictures for faces and records them in the index, the face book of what the user told Diffractor,
// and what is made of them together: similar faces, named people, Unknown and Hidden.
// Owned by docs/faces.md.

#ifndef DF_MODEL_FACES_SEARCH_H
#define DF_MODEL_FACES_SEARCH_H

#include "df_async.h"
#include "df_base.h"
#include "libdesktop/sys/sync.h"
#include "model_faces.h"
#include "model_faces_book.h"
#include "model_faces_groups.h"
#include "util_interfaces.h"

#ifdef __cplusplus
extern "C"
{
#endif

struct df_av_key_frame;
struct df_av_key_frame_codec;
struct df_files;
struct df_file_type;
struct df_index_state;

typedef const struct df_file_type* df_file_type_ref;

enum
{
	DF_FACE_STORE_BLOCK_BITS = 10,
	DF_FACE_STORE_BLOCK_SIZE = 1u << 10,
	DF_FACE_STORE_MAX_BLOCKS = 1u << 14
};

/* ---- Picture run and face entry ------------------------------------------------------------------------------ */

/* One picture's faces in the store, which are consecutive: docs/faces.md#52-the-face-store. */
typedef struct df_picture_run
{
	int64_t stamp; /* UTC 100ns intervals since 1601 */
	ld_size extent;
	df_interned path;
	uint32_t first;
	uint32_t model;
	uint32_t retired; /* accessed atomically: 0 = current, 1 = retired */
	uint16_t count;
	uint8_t status; /* df_faces_record_status */
	uint8_t detection_revision;
	bool video;
} df_picture_run;

/* Whether run has not been replaced or retired. Any thread. */
bool df_picture_run_is_current(const df_picture_run* run);

/* What the store holds of a face beside its face hash: its box and landmarks as fractions of the upright
   picture, in 16 bits, and its measures. */
typedef struct df_face_entry
{
	int16_t box[4];
	int16_t marks[DF_FACES_LANDMARK_COUNT * 2];
	uint32_t run;
	uint32_t time_ms; /* In a video, the frame it was found in, in ms; 0 in a picture. */
	uint16_t eye_distance;
	uint8_t confidence;
	uint8_t frontal;
	uint8_t flags;
	uint8_t position;
	bool has_hash;
} df_face_entry;

df_rectd df_face_entry_bounds(const df_face_entry* e);
df_pointd df_face_entry_mark(const df_face_entry* e, int32_t i);

static inline bool df_face_entry_is_good(const df_face_entry* e)
{
	return (e->flags & DF_FACES_FLAG_GOOD) != 0;
}

static inline bool df_face_entry_is_hidden(const df_face_entry* e)
{
	return (e->flags & DF_FACES_FLAG_HIDDEN) != 0;
}

/* ---- The face store (df_shared) ------------------------------------------------------------------------------ */

/* Every picture's faces, appended by one writer at a time - the load at start, then the scan - in blocks
   that never move, so a face's number resolves without a lock and what it names never changes once the
   counts that include it are published. */
typedef struct df_face_store df_face_store;

/* Creates an empty face store (refs 1), or NULL on allocation failure. Caller releases with df_face_store_release. */
df_face_store* df_face_store_create(void);
const df_face_store* df_face_store_retain(const df_face_store* store);
void df_face_store_release(const df_face_store* store);

/* Writer's side (one writer at a time). */
bool df_face_store_add(df_face_store* store, dd_string path, const df_faces_record* record);
void df_face_store_retire(df_face_store* store, dd_string path);
void df_face_store_publish(df_face_store* store);

/* Readers' side (any thread, while store is retained). */
uint32_t df_face_store_face_count(const df_face_store* store);
uint32_t df_face_store_run_count(const df_face_store* store);
uint64_t df_face_store_generation(const df_face_store* store);

const df_face_entry* df_face_store_entry(const df_face_store* store, uint32_t face);
const int8_t* df_face_store_values(const df_face_store* store, uint32_t face);
float df_face_store_scale(const df_face_store* store, uint32_t face);
df_faces_hash df_face_store_hash(const df_face_store* store, uint32_t face);
df_face_signature df_face_store_signature(const df_face_store* store, uint32_t face);
const df_picture_run* df_face_store_run(const df_face_store* store, uint32_t r);
const df_picture_run* df_face_store_run_of_face(const df_face_store* store, uint32_t face);

/* Copies run r's sparse dismissed names (df_array of df_array of interned dd_string) into out_lists. */
dd_status df_face_store_dismissed(const df_face_store* store, uint32_t r, df_array* out_lists);
/* Copies run r's sparse video seen spans (df_array of df_array of df_faces_time_span) into out_lists. */
dd_status df_face_store_seen(const df_face_store* store, uint32_t r, df_array* out_lists);

bool df_face_store_find(const df_face_store* store, dd_string path, uint32_t* out_run);
bool df_face_store_record(const df_face_store* store, dd_string path, df_faces_record* out);
bool df_face_store_face_at(const df_face_store* store, dd_string path, int32_t position, uint32_t* out_face);

/* ---- Similarity ---------------------------------------------------------------------------------------------- */

float df_faces_similarity_vector_at(const df_face_store* store, uint32_t face, const df_faces_vector* v);
float df_faces_similarity_at(const df_face_store* store, uint32_t a, uint32_t b);

typedef struct df_scored_face
{
	uint32_t face;
	float score;
} df_scored_face;

/* Every current face whose similarity to query reaches floor, strongest first. Fills out (initialized df_array of
   df_scored_face). Any thread. */
dd_status df_faces_similar_faces(const df_face_store* store, const df_faces_hash* query, float floor, df_array* out);

/* ---- Face terms (docs/faces.md#8-searching) ------------------------------------------------------------------ */

/* Retained active store, or NULL while face search is off. Caller releases with df_face_store_release. Any thread. */
const df_face_store* df_faces_active_store(void);
void df_faces_set_active_store(const df_face_store* store);

typedef struct df_face_term
{
	char file[DF_NAME_CAP];
	int32_t position;
} df_face_term;

bool df_faces_parse_face_term(dd_string text, df_face_term* out);
dd_string df_faces_format_face_term(dd_string file, int32_t position, dd_slice_u8 out);

/* The faces a term names: at most 8 files of that name, in path order, each at that position. Fills out (initialized
   df_array of uint32_t). Any thread. */
dd_status df_faces_named(const df_face_store* store, const df_face_term* term, df_array* out);

/* Immutable set of interned picture paths shared between threads. */
typedef struct df_face_picture_set
{
	df_shared shared; /* kind DF_SHARED_FACE_PICTURES */
	df_hash keys;     /* df_item_key(path) -> 1 */
} df_face_picture_set;

const df_face_picture_set* df_face_picture_set_retain(const df_face_picture_set* set);
void df_face_picture_set_release(const df_face_picture_set* set);
bool df_face_picture_set_contains(const df_face_picture_set* set, dd_string path);

/* Retained picture set for `face:` term, or NULL while face search is off. Caller releases with
   df_face_picture_set_release. Any thread. */
const df_face_picture_set* df_faces_pictures_like(dd_string term);

/* Whether `@face` lists path. Any thread. */
bool df_faces_has_found_faces(dd_string path);

/* ---- Overview queries & faces on a picture ------------------------------------------------------------------- */

/* Retained active overview, or NULL while face search is off. Caller releases with df_overview_release. Any thread. */
const df_overview* df_faces_active_overview(void);
void df_faces_set_active_overview(const df_overview* o);

/* Confirmed people in path from active overview. Fills out_names (initialized df_array of interned dd_string). */
dd_status df_faces_people_in(dd_string path, df_array* out_names);

/* Whether a picture's run holds a visible face (not marked not-a-face). Any thread. */
bool df_faces_holds_faces(const df_face_store* store, const df_overview* o, const df_picture_run* run);

typedef struct df_face_on_picture
{
	uint32_t face;
	df_rectd box;
	dd_string name; /* interned; empty if unnamed */
	bool offered;
	uint32_t pictures;
	uint32_t suggested;
	bool has_frame_ms;
	uint32_t frame_ms;
} df_face_on_picture;

/* The faces found on path, in stable order, without hidden faces or hidden people. Fills out (initialized df_array
   of df_face_on_picture). Any thread. */
dd_status df_faces_on_picture(const df_face_store* store, const df_overview* o, df_face_book* book, dd_string path,
                              df_array* out);

/* ---- Decoding & video frames --------------------------------------------------------------------------------- */

/* Decodes a picture to fit bound as face search reads one. Returns df_image (refs 1) or NULL. Caller releases. */
const df_image* df_decode_for_faces(struct df_files* ff, dd_string path, df_file_type_ref ft, dd_view_u8 bytes,
                                    ld_size bound);

/* Decodes a photo or video frame at time_ms to fit bound. Returns df_image (refs 1) or NULL. Caller releases. */
const df_image* df_decode_face_source(struct df_files* ff, dd_string path, df_file_type_ref ft, bool video,
                                      uint32_t time_ms, ld_size bound);

typedef struct df_face_frames
{
	const struct df_av_key_frame_codec* codec; /* retained */
	df_array frames;                           /* df_av_key_frame */
	df_array valid;                            /* uint8_t: 1 if frame i was read */
} df_face_frames;

void df_face_frames_init(df_face_frames* ff);
void df_face_frames_free(df_face_frames* ff);

df_face_frames df_read_face_frames(dd_string path, dd_view_u32 times_ms);
const df_image* df_decode_face_frame(const df_face_frames* read, size_t frame, ld_size bound);

/* ---- Scan progress, I/O gate, book keeping ------------------------------------------------------------------- */

typedef struct df_scan_progress
{
	uint32_t eligible;
	uint32_t done;
	uint32_t unreadable;
	uint32_t waiting;
	uint32_t faces;
	bool running;
	double rate;
	uint64_t retry_at_ms;
	bool schedule_failed;
} df_scan_progress;

static inline uint32_t df_scan_progress_left(const df_scan_progress* p)
{
	const uint32_t settled = p->done + p->unreadable + p->waiting;
	return p->eligible > settled ? p->eligible - settled : 0;
}

typedef struct df_scan_io_count
{
	int32_t active;
	int32_t not_seek_free;
} df_scan_io_count;

typedef struct df_scan_io_gate
{
	sys_mutex mutex;
	sys_event changed;
	df_scan_io_count index;
	df_scan_io_count faces;
} df_scan_io_gate;

typedef struct df_scan_io_permit
{
	df_scan_io_gate* owner;
	bool face;
	bool seek_free;
} df_scan_io_permit;

void df_scan_io_gate_init(df_scan_io_gate* gate);
void df_scan_io_gate_free(df_scan_io_gate* gate);
bool df_scan_io_gate_start_index(df_scan_io_gate* gate, bool seek_free, df_scan_io_permit* out);
bool df_scan_io_gate_try_start_face(df_scan_io_gate* gate, bool seek_free, df_scan_io_permit* out);
void df_scan_io_permit_release(df_scan_io_permit* permit);

typedef enum df_book_keeping
{
	DF_BOOK_KEEPING_OPENING = 0,
	DF_BOOK_KEEPING_KEPT,
	DF_BOOK_KEEPING_UNSAVED,
	DF_BOOK_KEEPING_SHARED,
	DF_BOOK_KEEPING_MEMORY
} df_book_keeping;

/* ---- Face search controller ---------------------------------------------------------------------------------- */

typedef struct df_face_search
{
	struct df_index_state* index;

	uint32_t enabled; /* atomic */
	uint32_t photos;  /* atomic */
	uint32_t videos;  /* atomic */
	uint32_t paused;  /* atomic */

	df_shared_slot store;
	df_face_store* loading; /* owned by DF_QUEUE_DATABASE during load */
	df_shared_slot overview;
	uint64_t session; /* atomic via mutex/atomic */

	uint32_t scanning;         /* atomic */
	uint32_t scan_wanted;      /* atomic */
	uint32_t overview_running; /* atomic */
	uint32_t overview_wanted;  /* atomic */
	uint32_t names_changed;    /* atomic */
	uint32_t in_flight;        /* atomic */
	int64_t bytes_in_flight;   /* guarded by rw */

	df_scan_io_gate scan_io;

	sys_mutex rw;
	df_scan_progress progress;
	dd_string priority; /* interned; empty if none */
	df_array failures;  /* internal path_failure entries */
	df_hash failure_by_path;
	df_array absent_folders; /* interned dd_string */
	df_hash absent_by_path;
	double rate_start_ms;
	size_t rate_count;

	df_array results; /* internal scan_result entries */
	df_array marks;   /* internal restamp_mark entries */
	sys_event wake;

	df_face_book book;
	uint32_t book_keeping; /* atomic df_book_keeping */
	dd_string book_path;   /* interned */
	df_handoff_queue book_writes;
} df_face_search;

void df_face_search_init(df_face_search* fs, struct df_index_state* index);
void df_face_search_free(df_face_search* fs);

void df_face_search_configure(df_face_search* fs, bool photos, bool videos, bool paused);
bool df_face_search_is_enabled(const df_face_search* fs);
bool df_face_search_is_scanning(const df_face_search* fs);
bool df_face_search_reads_photos(const df_face_search* fs);
bool df_face_search_reads_videos(const df_face_search* fs);
bool df_face_search_is_paused(const df_face_search* fs);
uint64_t df_face_search_session(const df_face_search* fs);

/* Releases the detector, embedder, scratch arena and decoder buffers of every face worker thread not running a task,
   and with the last of them the networks. Any thread. */
void df_face_search_trim_idle_workers(void);

const df_face_store* df_face_search_store(df_face_search* fs);
const df_overview* df_face_search_current_overview(df_face_search* fs);
df_scan_progress df_face_search_progress(const df_face_search* fs);
uint32_t df_face_search_faces_found(df_face_search* fs);
bool df_face_search_is_settled(df_face_search* fs);

/* Database load callbacks (DF_QUEUE_DATABASE). */
void df_face_search_load(df_face_search* fs, dd_string path, dd_view_u8 record);
void df_face_search_loaded(df_face_search* fs);
void df_face_search_bind_legacy_signatures(df_face_search* fs);

void df_face_search_turn_on(df_face_search* fs, bool photos, bool videos);
void df_face_search_turn_off(df_face_search* fs);
/* Embed first in the caller's block. Stops the scan and returns the block to done on the UI thread, even if
   the database queue refuses it. Check session before applying the result. */
typedef struct df_face_deletion
{
	df_ui_parcel parcel;
	df_ui_parcel_fn* done;
	uint64_t session;
	uint64_t book_generation;
	bool forget;
	bool forgotten;
	bool deleted;
} df_face_deletion;

void df_face_search_delete_data(df_face_search* fs, df_face_deletion* request, df_ui_parcel_fn* done);
void df_face_search_pause(df_face_search* fs, bool paused);
void df_face_search_start_scan(df_face_search* fs);
void df_face_search_retry_due(df_face_search* fs, uint64_t now_ms);
void df_face_search_prioritize(df_face_search* fs, dd_string path);
void df_face_search_queue_overview(df_face_search* fs);
bool df_face_search_is_grouping(const df_face_search* fs);
void df_face_search_queue_overview_if_stale(df_face_search* fs);
void df_face_search_names_may_have_changed(df_face_search* fs);

void df_face_search_book_opened(df_face_search* fs, dd_string path, df_book_keeping keeping);
void df_face_search_book_written(df_face_search* fs, bool written);
df_book_keeping df_face_search_book_state(const df_face_search* fs);
bool df_face_search_is_book_kept(const df_face_search* fs);
bool df_face_search_can_change_book(const df_face_search* fs);
bool df_face_search_book_needs_polling(const df_face_search* fs);
dd_string df_face_search_book_path(const df_face_search* fs);
void df_face_search_take_book_writes(df_face_search* fs, df_array* out);

void df_face_search_restamp(df_face_search* fs, dd_string path, int64_t from, int64_t to,
                            dd_orientation orientation_from, dd_orientation orientation_to);

df_face_book* df_face_search_book(df_face_search* fs);

/* Runs body over [0, count) in the pieces the overview lends to DF_QUEUE_FACES_WORK, and returns once every piece is
   done, whether or not a helper ran. For tests. */
void df_faces_lend_work_for_test(size_t count, df_faces_parallel_task_fn* body, void* task_ctx);

#ifdef __cplusplus
}
#endif

#endif
