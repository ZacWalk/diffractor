// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Faces - the face regions a picture's metadata names, packed as the index keeps them, and face
// detection: the faces in a decoded picture as boxes and landmarks in the upright space the picture is shown
// in, in a stable order. Owned by docs/faces.md. Nothing here reads a file, touches the database or needs a
// window; libmug finds the faces and makes their vectors, and model_faces.c hands it the decoded pictures.

#ifndef DF_MODEL_FACES_H
#define DF_MODEL_FACES_H

#include "df_base.h"
#include "libmug/detect.h"
#include "libmug/embed.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

static inline bool df_rectd_has_area(df_rectd r)
{
	return r.width > 0.0 && r.height > 0.0;
}

/* A face region as a file's metadata keeps it: whom it names, if anyone, and where it is on the picture
   as stored - fractions of its width and height from its top left - where the file says. */
typedef struct df_faces_stored_region
{
	dd_string name; /* interned */
	bool has_area;
	df_rectd area;
} df_faces_stored_region;

typedef struct df_faces_stored_region_view
{
	const df_faces_stored_region* p;
	size_t len;
} df_faces_stored_region_view;

/* A face region as the index keeps it: whom it names, if anyone, and where it is as fractions of the
   upright picture, empty where the file places it nowhere or its place is no longer known. */
typedef struct df_faces_named_region
{
	dd_string name; /* interned */
	df_rectd area;
} df_faces_named_region;

typedef struct df_faces_named_region_view
{
	const df_faces_named_region* p;
	size_t len;
} df_faces_named_region_view;

static inline bool df_faces_named_region_has_area(const df_faces_named_region* r)
{
	return r->area.width > 0.0 && r->area.height > 0.0;
}

bool df_faces_named_region_eq(const df_faces_named_region* a, const df_faces_named_region* b);

/* The space a packet's areas were measured in, by the shape of the picture mwg-rs:AppliedToDimensions names
   - `applied_to`, empty where it names none - against the stored picture's: docs/faces.md#22-where-a-region-is. */
typedef enum df_faces_region_space
{
	DF_FACES_SPACE_STORED = 0,
	DF_FACES_SPACE_UPRIGHT = 1,
	/* The picture has been cropped since: its areas no longer say where anything is. */
	DF_FACES_SPACE_STALE = 2,
} df_faces_region_space;

df_faces_region_space df_faces_space_of_regions(ld_size applied_to, ld_size stored, dd_orientation orientation);

/* A file's face regions turned upright: docs/faces.md#22-where-a-region-is. Writes df_faces_named_region
   records into out (caller initializes/frees out). */
dd_status df_faces_upright_regions(df_faces_stored_region_view regions, ld_size applied_to, ld_size stored,
                                   dd_orientation orientation, df_array* out);

df_rectd df_faces_to_upright(df_rectd stored, dd_orientation orientation);
df_rectd df_faces_to_stored(df_rectd upright, dd_orientation orientation);

/* Packs stored regions as one interned string, as an item's metadata holds them. */
dd_string df_faces_pack_regions(df_faces_stored_region_view regions, ld_size applied_to);

/* Unpacks regions into out (df_array of df_faces_named_region; names are interned). */
dd_status df_faces_unpack_regions(dd_string packed, ld_size stored, dd_orientation orientation, df_array* out);

enum
{
	DF_FACES_LANDMARK_COUNT = 5,
	DF_FACES_VECTOR_SIZE = MUG_VECTOR_SIZE,
	DF_FACES_VIDEO_SLICES = 256,
	DF_FACES_DETECTION_REVISION = 1
};

/* Both eye centres, the nose tip, then both mouth corners, in that order: the detector's. */
typedef struct df_faces_landmarks
{
	df_pointd points[DF_FACES_LANDMARK_COUNT];
} df_faces_landmarks;

/* Kept together so measurement has one place to correct. See docs/faces.md. */
typedef struct df_faces_tuning
{
	int32_t detector_confidence;
	int32_t detector_edge;
	double min_face_edge_fraction;
	int32_t decode_edge;
	int32_t max_faces;
	double max_outside;
	double good_eye_distance;
	double good_frontal;
	int32_t good_confidence;
	float similar;
	float confident;
	float margin;
	float same_face;
	int32_t exemplars;
	float video_same;
	float video_nearby;
} df_faces_tuning;

const df_faces_tuning* df_faces_defaults(void);

typedef struct df_faces_face
{
	df_rectd bounds;
	df_faces_landmarks marks;
	int32_t confidence;
} df_faces_face;

typedef struct df_faces_set
{
	ld_size extent;
	df_array faces; /* df_faces_face */
} df_faces_set;

void df_faces_set_init(df_faces_set* self);
void df_faces_set_free(df_faces_set* self);

/* libmug's detector and embedder, each made over the networks every thread shares. Null where libmug
   cannot make one. Caller frees with df_faces_destroy_detector / df_faces_destroy_embedder. */
mug_detector* df_faces_make_detector(void);
void df_faces_destroy_detector(mug_detector* detector);

mug_embedder* df_faces_make_embedder(void);
void df_faces_destroy_embedder(mug_embedder* embedder);

/* Initializes a growable scratch arena for a worker thread; caller frees with dd_arena_free. */
void df_faces_init_scratch(dd_arena* scratch);

/* The faces in one decoded picture - packed 32-bit or NV12 - found by libmug, upright. */
dd_status df_faces_find(const mug_detector* detector, dd_arena* scratch, const df_image* surface,
                        const df_faces_tuning* t, df_faces_set* out);

ld_size df_faces_upright_extent(ld_size extent, dd_orientation orientation);

/* ---- Embedding (docs/faces.md#42-alignment, #43-embedding) ------------------------------------------- */

typedef struct df_faces_vector
{
	float v[DF_FACES_VECTOR_SIZE];
} df_faces_vector;

bool df_faces_embed(const mug_embedder* embedder, dd_arena* scratch, const df_image* decoded, df_faces_landmarks marks,
                    df_faces_vector* result, const df_faces_tuning* t);

/* A square of the upright picture as the Faces view shows a face, `edge` pixels a side, cut from a
   packed decode. Returns a df_image with refs 1 (caller releases with df_image_release), or NULL. */
df_image* df_faces_cut_tile(const df_image* decoded, df_rectd upright_box, int32_t edge);

/* One number for everything a face hash depends on. */
uint32_t df_faces_model_id(void);

/* ---- Quality (docs/faces.md#44-quality) --------------------------------------------------------------- */

typedef struct df_faces_quality
{
	double eye_distance;
	double frontal;
} df_faces_quality;

df_faces_quality df_faces_measure_quality(df_faces_landmarks marks);
bool df_faces_is_good(df_faces_quality quality, int32_t confidence, const df_faces_tuning* t);

/* ---- Face hashes (docs/faces.md#51-the-face-record) --------------------------------------------------- */

typedef struct df_faces_hash
{
	int8_t values[DF_FACES_VECTOR_SIZE];
	float scale;
} df_faces_hash;

static inline bool df_faces_hash_is_empty(const df_faces_hash* h)
{
	return h->scale <= 0.0f;
}

bool df_faces_hash_eq(const df_faces_hash* a, const df_faces_hash* b);

df_faces_hash df_faces_quantize(const df_faces_vector* v);
int32_t df_faces_dot_values(const int8_t* a, const int8_t* b);
float df_faces_similarity_hash(const df_faces_hash* a, const df_faces_hash* b);
float df_faces_similarity_vector(const df_faces_vector* a, const df_faces_vector* b);

/* ---- The face record (docs/faces.md#51-the-face-record) ----------------------------------------------- */

typedef struct df_faces_time_span
{
	uint32_t start;
	uint32_t end;
} df_faces_time_span;

typedef enum df_faces_record_status
{
	DF_FACES_RECORD_READ = 0,
	DF_FACES_RECORD_UNDECODABLE = 1,
} df_faces_record_status;

typedef enum df_faces_flag
{
	DF_FACES_FLAG_GOOD = 1u << 0,
	DF_FACES_FLAG_HIDDEN = 1u << 1,
	DF_FACES_FLAG_IN_REGION = 1u << 2,
} df_faces_flag;

typedef struct df_faces_found_face
{
	df_rectd box;
	df_faces_landmarks marks;
	uint8_t confidence;
	uint8_t frontal;
	uint16_t eye_distance;
	uint8_t flags;
	df_faces_hash hash;
	df_array dismissed; /* dd_string (interned) */
	uint32_t time_ms;
	df_array seen; /* df_faces_time_span */
} df_faces_found_face;

typedef struct df_faces_found_face_view
{
	const df_faces_found_face* p;
	size_t len;
} df_faces_found_face_view;

void df_faces_found_face_init(df_faces_found_face* self);
void df_faces_found_face_free(df_faces_found_face* self);
dd_status df_faces_found_face_copy(df_faces_found_face* dst, const df_faces_found_face* src);
bool df_faces_found_face_eq(const df_faces_found_face* a, const df_faces_found_face* b);

static inline bool df_faces_found_face_is_good(const df_faces_found_face* f)
{
	return (f->flags & DF_FACES_FLAG_GOOD) != 0;
}

static inline bool df_faces_found_face_is_hidden(const df_faces_found_face* f)
{
	return (f->flags & DF_FACES_FLAG_HIDDEN) != 0;
}

typedef struct df_faces_record
{
	uint32_t model;
	int64_t stamp; /* UTC 100ns intervals since 1601 */
	ld_size extent;
	df_faces_record_status status;
	df_array faces; /* df_faces_found_face */
	uint8_t detection_revision;
	bool video;
} df_faces_record;

void df_faces_record_init(df_faces_record* self);
void df_faces_record_free(df_faces_record* self);
dd_status df_faces_record_copy(df_faces_record* dst, const df_faces_record* src);
bool df_faces_record_eq(const df_faces_record* a, const df_faces_record* b);

/* Packs record into out_bytes (df_array of uint8_t). Exact byte-for-byte format as C++. */
dd_status df_faces_pack_record(const df_faces_record* record, df_array* out_bytes);

/* Unpacks data into out (caller initializes/frees out). Returns DD_MALFORMED for unknown/corrupt data. */
dd_status df_faces_unpack_record(dd_view_u8 data, df_faces_record* out);

/* Turns a record's boxes and landmarks when orientation changes without changing pixels. */
void df_faces_turn_record(df_faces_record* record, dd_orientation from, dd_orientation to);

/* Carries hidden marks and dismissals from `from` onto matching faces in `to`. */
dd_status df_faces_carry_marks(const df_faces_record* from, df_faces_record* to);

/* ---- Reading a picture (docs/faces.md#4-finding-a-face) ----------------------------------------------- */

double df_faces_region_overlap(df_rectd face_box, df_rectd region);

/* Fills out_indices (df_array of int32_t, same length as regions) with each region's matched face index or -1. */
dd_status df_faces_match_regions(df_faces_named_region_view regions, df_faces_found_face_view faces,
                                 df_array* out_indices);

/* Detects, measures and embeds faces in decoded, returning the record in *out. */
dd_status df_faces_read_record(const mug_detector* detector, const mug_embedder* embedder, dd_arena* scratch,
                               const df_image* decoded, df_faces_named_region_view regions, const df_faces_tuning* t,
                               df_faces_record* out);

/* ---- Reading a video (docs/faces.md#33-videos) -------------------------------------------------------- */

typedef bool df_faces_video_read_fn(void* ctx, double from_seconds, double* out_time);

int32_t df_faces_read_video_slices(double length, df_faces_video_read_fn* read_fn, void* ctx, int32_t slices);

typedef struct df_faces_video_frame
{
	double time;
	df_faces_record found;
} df_faces_video_frame;

typedef struct df_faces_video_frame_view
{
	const df_faces_video_frame* p;
	size_t len;
} df_faces_video_frame_view;

dd_status df_faces_merge_video_frames(df_faces_video_frame_view frames, double length, const df_faces_tuning* t,
                                      df_faces_record* out);

#ifdef __cplusplus
}
#endif

#endif
