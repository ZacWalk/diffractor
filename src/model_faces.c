// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The rules faces obey outside the networks: a file's face regions packed as the file states them and
// turned upright as they are read; decoded pictures handed to libmug as it reads them, and what it finds returned
// as Diffractor measures faces; and the face record a picture's faces are kept in. Owned by docs/faces.md. No
// file, database or window is touched here.

#include "model_faces.h"

#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/utf.h"

#include <math.h>

static const double FACES_PI = 3.14159265358979323846;

/* ---- Regions ------------------------------------------------------------------------------------------------- */

static df_pointd upright_point(df_pointd p, dd_orientation orientation)
{
	switch (orientation)
	{
	case DD_ORIENTATION_TOP_RIGHT: return (df_pointd){1.0 - p.x, p.y};
	case DD_ORIENTATION_BOTTOM_RIGHT: return (df_pointd){1.0 - p.x, 1.0 - p.y};
	case DD_ORIENTATION_BOTTOM_LEFT: return (df_pointd){p.x, 1.0 - p.y};
	case DD_ORIENTATION_LEFT_TOP: return (df_pointd){p.y, p.x};
	case DD_ORIENTATION_RIGHT_TOP: return (df_pointd){1.0 - p.y, p.x};
	case DD_ORIENTATION_RIGHT_BOTTOM: return (df_pointd){1.0 - p.y, 1.0 - p.x};
	case DD_ORIENTATION_LEFT_BOTTOM: return (df_pointd){p.y, 1.0 - p.x};
	case DD_ORIENTATION_NONE:
	case DD_ORIENTATION_TOP_LEFT: return p;
	}
	return p;
}

static df_pointd stored_point(df_pointd p, dd_orientation orientation)
{
	switch (orientation)
	{
	case DD_ORIENTATION_TOP_RIGHT: return (df_pointd){1.0 - p.x, p.y};
	case DD_ORIENTATION_BOTTOM_RIGHT: return (df_pointd){1.0 - p.x, 1.0 - p.y};
	case DD_ORIENTATION_BOTTOM_LEFT: return (df_pointd){p.x, 1.0 - p.y};
	case DD_ORIENTATION_LEFT_TOP: return (df_pointd){p.y, p.x};
	case DD_ORIENTATION_RIGHT_TOP: return (df_pointd){p.y, 1.0 - p.x};
	case DD_ORIENTATION_RIGHT_BOTTOM: return (df_pointd){1.0 - p.y, 1.0 - p.x};
	case DD_ORIENTATION_LEFT_BOTTOM: return (df_pointd){1.0 - p.y, p.x};
	case DD_ORIENTATION_NONE:
	case DD_ORIENTATION_TOP_LEFT: return p;
	}
	return p;
}

static df_rectd span_of(df_pointd a, df_pointd b)
{
	const double left = a.x < b.x ? a.x : b.x;
	const double top = a.y < b.y ? a.y : b.y;
	const double right = a.x > b.x ? a.x : b.x;
	const double bottom = a.y > b.y ? a.y : b.y;
	return (df_rectd){left, top, right - left, bottom - top};
}

df_rectd df_faces_to_upright(df_rectd stored, dd_orientation orientation)
{
	const df_pointd tl = {stored.x, stored.y};
	const df_pointd br = {stored.x + stored.width, stored.y + stored.height};
	return span_of(upright_point(tl, orientation), upright_point(br, orientation));
}

df_rectd df_faces_to_stored(df_rectd upright, dd_orientation orientation)
{
	const df_pointd tl = {upright.x, upright.y};
	const df_pointd br = {upright.x + upright.width, upright.y + upright.height};
	return span_of(stored_point(tl, orientation), stored_point(br, orientation));
}

bool df_faces_named_region_eq(const df_faces_named_region* a, const df_faces_named_region* b)
{
	return dd_string_eq(a->name, b->name) && a->area.x == b->area.x && a->area.y == b->area.y &&
	       a->area.width == b->area.width && a->area.height == b->area.height;
}

static bool same_shape(ld_size a, ld_size b)
{
	if (a.width <= 0 || a.height <= 0 || b.width <= 0 || b.height <= 0)
	{
		return false;
	}
	const double ra = (double)a.width / (double)a.height;
	const double rb = (double)b.width / (double)b.height;
	const double mx = ra > rb ? ra : rb;
	return fabs(ra - rb) <= 0.01 * mx;
}

df_faces_region_space df_faces_space_of_regions(ld_size applied_to, ld_size stored, dd_orientation orientation)
{
	if (ld_size_is_empty(applied_to) || ld_size_is_empty(stored) || same_shape(applied_to, stored))
	{
		return DF_FACES_SPACE_STORED;
	}

	const ld_size shown = df_faces_upright_extent(stored, orientation);
	return (shown.width != stored.width || shown.height != stored.height) && same_shape(applied_to, shown)
	           ? DF_FACES_SPACE_UPRIGHT
	           : DF_FACES_SPACE_STALE;
}

dd_status df_faces_upright_regions(df_faces_stored_region_view regions, ld_size applied_to, ld_size stored,
                                   dd_orientation orientation, df_array* out)
{
	LD_CHECK(out != NULL);
	df_array_clear(out);

	const df_faces_region_space measured = df_faces_space_of_regions(applied_to, stored, orientation);
	if (regions.len > 0)
	{
		const dd_status st = df_array_reserve(out, regions.len);
		if (st != DD_OK)
		{
			return st;
		}
	}

	for (size_t i = 0; i < regions.len; ++i)
	{
		const df_faces_stored_region* region = &regions.p[i];
		df_faces_named_region* r = (df_faces_named_region*)df_array_push(out);
		if (r == NULL)
		{
			return DD_NO_MEMORY;
		}
		r->name = df_intern(region->name);

		if (region->has_area && measured != DF_FACES_SPACE_STALE)
		{
			const df_rectd area = measured == DF_FACES_SPACE_UPRIGHT ? region->area
			                                                         : df_faces_to_upright(region->area, orientation);
			if (df_rectd_has_area(area))
			{
				r->area = area;
			}
		}
	}

	return DD_OK;
}

enum
{
	UPRIGHT_REGIONS_VERSION = 1,
	STATED_REGIONS_VERSION = 2,
	STATED_HEADER_LEN = 11,
	STATED_FIELDS_LEN = 8,
	MAX_PACKED_REGIONS = 255
};

static const double STATED_AREA_SCALE = 16384.0;

static dd_string packable_name(dd_string name)
{
	if (name.len <= 255)
	{
		return name;
	}
	size_t end = 255;
	while (end > 0 && txt_utf8_is_continuation(name.p[end]))
	{
		--end;
	}
	return dd_string_make(name.p, end);
}

static df_rectd within_picture(df_rectd area)
{
	const double left = df_clamp_f64(area.x, 0.0, 1.0);
	const double top = df_clamp_f64(area.y, 0.0, 1.0);
	const double right = df_clamp_f64(area.x + area.width, 0.0, 1.0);
	const double bottom = df_clamp_f64(area.y + area.height, 0.0, 1.0);
	return (df_rectd){left, top, right - left, bottom - top};
}

static uint16_t encode_stated_coord(double v)
{
	const double scaled = isfinite(v) ? (double)llround(v * STATED_AREA_SCALE) : 0.0;
	const int32_t clamped = df_clamp_i32((int32_t)scaled, -32768, 32767);
	return (uint16_t)(int16_t)clamped;
}

dd_string df_faces_pack_regions(df_faces_stored_region_view regions, ld_size applied_to)
{
	if (regions.len == 0)
	{
		return dd_string_make(NULL, 0);
	}

	df_array packed;
	df_array_init(&packed, sizeof(uint8_t));
	uint8_t hdr[STATED_HEADER_LEN];
	dd_writer hw = dd_writer_make(dd_slice_u8_make(hdr, sizeof hdr));
	dd_write_u8(&hw, STATED_REGIONS_VERSION);
	dd_write_u8(&hw, STATED_HEADER_LEN);
	dd_write_u8(&hw, STATED_FIELDS_LEN);
	dd_write_u32le(&hw, (uint32_t)df_max_i32(0, applied_to.width));
	dd_write_u32le(&hw, (uint32_t)df_max_i32(0, applied_to.height));

	if (df_array_append(&packed, dd_writer_written(&hw)) != DD_OK)
	{
		df_array_free(&packed);
		return dd_string_make(NULL, 0);
	}

	for (size_t i = 0; i < regions.len && i < MAX_PACKED_REGIONS; ++i)
	{
		const df_faces_stored_region* region = &regions.p[i];
		const dd_string name = packable_name(region->name);
		uint8_t nlen = (uint8_t)name.len;

		if (df_array_append(&packed, dd_view_u8_make(&nlen, 1)) != DD_OK ||
		    (name.len > 0 && df_array_append(&packed, dd_string_bytes(name)) != DD_OK))
		{
			df_array_free(&packed);
			return dd_string_make(NULL, 0);
		}

		const bool has_area = region->has_area && df_rectd_has_area(region->area);
		uint8_t fbuf[STATED_FIELDS_LEN];
		dd_writer fw = dd_writer_make(dd_slice_u8_make(fbuf, sizeof fbuf));
		dd_write_u16le(&fw, has_area ? encode_stated_coord(region->area.x) : 0);
		dd_write_u16le(&fw, has_area ? encode_stated_coord(region->area.y) : 0);
		dd_write_u16le(&fw, has_area ? encode_stated_coord(region->area.width) : 0);
		dd_write_u16le(&fw, has_area ? encode_stated_coord(region->area.height) : 0);

		if (df_array_append(&packed, dd_writer_written(&fw)) != DD_OK)
		{
			df_array_free(&packed);
			return dd_string_make(NULL, 0);
		}
	}

	const dd_string interned = df_intern(dd_string_make(packed.p, packed.count));
	df_array_free(&packed);
	return interned;
}

dd_status df_faces_unpack_regions(dd_string packed, ld_size stored, dd_orientation orientation, df_array* out)
{
	LD_CHECK(out != NULL);
	df_array_clear(out);

	if (packed.len == 0)
	{
		return DD_OK;
	}

	dd_reader r = dd_reader_make(dd_string_bytes(packed));
	const uint8_t version = dd_read_u8(&r);
	if (r.failed || (version != UPRIGHT_REGIONS_VERSION && version != STATED_REGIONS_VERSION))
	{
		return DD_OK;
	}

	size_t fields_len = 8;
	ld_size applied_to = {0, 0};

	if (version == STATED_REGIONS_VERSION)
	{
		if (packed.len < STATED_HEADER_LEN)
		{
			return DD_OK;
		}
		const uint8_t header_len = dd_read_u8(&r);
		fields_len = dd_read_u8(&r);
		if (header_len < STATED_HEADER_LEN || fields_len < STATED_FIELDS_LEN || packed.len < header_len)
		{
			return DD_OK;
		}
		const uint32_t aw = dd_read_u32le(&r);
		const uint32_t ah = dd_read_u32le(&r);
		applied_to.width = (int32_t)(aw > (uint32_t)INT32_MAX ? (uint32_t)INT32_MAX : aw);
		applied_to.height = (int32_t)(ah > (uint32_t)INT32_MAX ? (uint32_t)INT32_MAX : ah);
		dd_read_seek(&r, header_len);
	}

	df_array stated;
	df_array_init(&stated, sizeof(df_faces_stored_region));

	while (dd_reader_left(&r) > 0)
	{
		const uint8_t name_len = dd_read_u8(&r);
		if (r.failed || dd_reader_left(&r) < (size_t)name_len + fields_len)
		{
			df_array_free(&stated);
			df_array_clear(out);
			return DD_OK;
		}

		const dd_view_u8 name_bytes = dd_read_bytes(&r, name_len);
		const dd_string name = df_intern(dd_string_of_bytes(name_bytes));
		const size_t fields_end = r.pos + fields_len;

		double values[4];
		for (int k = 0; k < 4; ++k)
		{
			const uint16_t raw = dd_read_u16le(&r);
			values[k] = version == STATED_REGIONS_VERSION ? (double)(int16_t)raw / STATED_AREA_SCALE
			                                              : (double)raw / 65535.0;
		}
		dd_read_seek(&r, fields_end);

		const df_rectd area = {values[0], values[1], values[2], values[3]};
		const bool has_area = df_rectd_has_area(area);

		if (version == STATED_REGIONS_VERSION)
		{
			df_faces_stored_region* sr = (df_faces_stored_region*)df_array_push(&stated);
			if (sr == NULL)
			{
				df_array_free(&stated);
				return DD_NO_MEMORY;
			}
			sr->name = name;
			sr->has_area = has_area;
			sr->area = area;
		}
		else
		{
			df_faces_named_region* nr = (df_faces_named_region*)df_array_push(out);
			if (nr == NULL)
			{
				df_array_free(&stated);
				return DD_NO_MEMORY;
			}
			nr->name = name;
			nr->area = has_area ? area : (df_rectd){0.0, 0.0, 0.0, 0.0};
		}
	}

	if (version == UPRIGHT_REGIONS_VERSION)
	{
		df_array_free(&stated);
		return DD_OK;
	}

	const df_faces_stored_region_view sv = {(const df_faces_stored_region*)stated.p, stated.count};
	const dd_status st = df_faces_upright_regions(sv, applied_to, stored, orientation, out);
	df_array_free(&stated);
	if (st != DD_OK)
	{
		return st;
	}

	for (size_t i = 0; i < out->count; ++i)
	{
		df_faces_named_region* nr = (df_faces_named_region*)df_array_at(out, i);
		if (!df_faces_named_region_has_area(nr))
		{
			continue;
		}
		nr->area = within_picture(nr->area);
		if (!df_faces_named_region_has_area(nr))
		{
			nr->area = (df_rectd){0.0, 0.0, 0.0, 0.0};
		}
	}

	return DD_OK;
}

/* ---- Tuning and shared networks ------------------------------------------------------------------------------ */

const df_faces_tuning* df_faces_defaults(void)
{
	static const df_faces_tuning t = {
		.detector_confidence = 70,
		.detector_edge = 640,
		.min_face_edge_fraction = 0.03,
		.decode_edge = 1600,
		.max_faces = 64,
		.max_outside = 0.25,
		.good_eye_distance = 28.0,
		.good_frontal = 0.6,
		.good_confidence = 80,
		.similar = 0.363f,
		.confident = 0.50f,
		.margin = 0.05f,
		.same_face = 0.8f,
		.exemplars = 64,
		.video_same = 0.6f,
		.video_nearby = 0.45f,
	};
	return &t;
}

ld_size df_faces_upright_extent(ld_size extent, dd_orientation orientation)
{
	return dd_orientation_swaps_axes(orientation) ? (ld_size){extent.height, extent.width} : extent;
}

/* A network over the weights compiled into the program, held only while a detector or an embedder uses it
   (docs/faces.md#43-embedding). */
typedef struct shared_network
{
	mug_network_model model;
	mug_network* network;
	uint32_t users;
	bool failed;
} shared_network;

static sys_mutex networks_mutex;
static shared_network shared_yunet = {.model = MUG_YUNET};
static shared_network shared_sface = {.model = MUG_SFACE};
static uint32_t shared_model_id; /* atomic; 0 until known */

/* Needs networks_mutex. Answers NULL, and counts no user, when the network cannot be loaded. */
static mug_network* take_network(shared_network* n)
{
	if (n->network == NULL && !n->failed)
	{
		const mug_network_config cfg = {n->model, mug_model_blob(n->model)};
		dd_error err;
		memset(&err, 0, sizeof err);
		if (cfg.weights.len > 0 &&
		    mug_network_create(&cfg, df_alloc_process_for(DF_MEMORY_FACE_NETWORKS), &n->network, &err) != DD_OK)
		{
			df_log(df_cs("take_network"), df_cs(err.text));
			n->network = NULL;
		}
		/* The model id covers the networks that loaded, so one missing when it is worked out stays missing. */
		n->failed = n->network == NULL && sys_atomic_load_u32(&shared_model_id) == 0;
	}
	if (n->network != NULL)
	{
		++n->users;
	}
	return n->network;
}

/* Needs networks_mutex. */
static void give_back_network(shared_network* n)
{
	LD_CHECK(n->users > 0);
	if (--n->users == 0)
	{
		mug_network_destroy(n->network, df_alloc_process_for(DF_MEMORY_FACE_NETWORKS));
		n->network = NULL;
	}
}

static mug_network* acquire_network(shared_network* n)
{
	sys_mutex_lock_exclusive(&networks_mutex);
	mug_network* network = take_network(n);
	sys_mutex_unlock_exclusive(&networks_mutex);
	return network;
}

static void release_network(shared_network* n)
{
	sys_mutex_lock_exclusive(&networks_mutex);
	give_back_network(n);
	sys_mutex_unlock_exclusive(&networks_mutex);
}

static mug_detector_config detector_config(void)
{
	mug_detector_config cfg = mug_detector_default_config();
	cfg.max_edge = (int32_t)df_mul_div(df_faces_defaults()->detector_edge, 8, 5);
	return cfg;
}

static mug_detect_options detect_options_of(const df_faces_tuning* t)
{
	mug_detect_options opts = mug_detect_default_options();
	opts.confidence = t->detector_confidence;
	opts.edge = t->detector_edge;
	opts.min_face_edge = t->min_face_edge_fraction;
	return opts;
}

static bool libmug_view(const df_image* surface, bool luma_only, dd_image_view* out_view)
{
	if (surface == NULL || surface->pixels.pixels == NULL || surface->pixels.width <= 0 || surface->pixels.height <= 0)
	{
		return false;
	}

	dd_image_view v = df_image_view(surface);
	const bool packed = (v.format == DD_PIXEL_BGRX8 || v.format == DD_PIXEL_BGRA8);
	const bool nv12 = (v.format == DD_PIXEL_NV12 && (v.width % 2 == 0) && (v.height % 2 == 0));
	if (!packed && !nv12)
	{
		return false;
	}

	if (nv12 && luma_only)
	{
		v.format = DD_PIXEL_GRAY8;
		v.chroma = NULL;
		v.chroma_stride = 0;
	}

	if (mug_view_check(&v) != DD_OK)
	{
		return false;
	}

	*out_view = v;
	return true;
}

mug_detector* df_faces_make_detector(void)
{
	const mug_network* network = acquire_network(&shared_yunet);
	if (network == NULL)
	{
		return NULL;
	}
	const mug_detector_config cfg = detector_config();
	mug_detector* detector = NULL;
	dd_error err;
	memset(&err, 0, sizeof err);
	if (mug_detector_create(&cfg, network, df_alloc(), &detector, &err) != DD_OK)
	{
		df_log(df_cs("df_faces_make_detector"), df_cs(err.text));
		release_network(&shared_yunet);
		return NULL;
	}
	return detector;
}

void df_faces_destroy_detector(mug_detector* detector)
{
	if (detector != NULL)
	{
		mug_detector_destroy(detector, df_alloc());
		release_network(&shared_yunet);
	}
}

mug_embedder* df_faces_make_embedder(void)
{
	const mug_network* network = acquire_network(&shared_sface);
	if (network == NULL)
	{
		return NULL;
	}
	mug_embedder* embedder = NULL;
	dd_error err;
	memset(&err, 0, sizeof err);
	if (mug_embedder_create(NULL, network, df_alloc(), &embedder, &err) != DD_OK)
	{
		df_log(df_cs("df_faces_make_embedder"), df_cs(err.text));
		release_network(&shared_sface);
		return NULL;
	}
	return embedder;
}

void df_faces_destroy_embedder(mug_embedder* embedder)
{
	if (embedder != NULL)
	{
		mug_embedder_destroy(embedder, df_alloc());
		release_network(&shared_sface);
	}
}

void df_faces_init_scratch(dd_arena* scratch)
{
	LD_CHECK(scratch != NULL);
	const mug_detector_config cfg = detector_config();
	dd_arena_init_growable(scratch, df_alloc(), mug_detect_scratch_size(&cfg, df_faces_defaults()->detector_edge));
}

void df_faces_set_init(df_faces_set* self)
{
	LD_CHECK(self != NULL);
	memset(self, 0, sizeof *self);
	df_array_init(&self->faces, sizeof(df_faces_face));
}

void df_faces_set_free(df_faces_set* self)
{
	LD_CHECK(self != NULL);
	df_array_free(&self->faces);
	self->extent = (ld_size){0, 0};
}

static dd_status detect_into_set(const mug_detector* detector, dd_arena* scratch, const dd_image_view* picture,
                                 const mug_detect_options* options, df_faces_set* out)
{
	df_array_clear(&out->faces);
	out->extent = (ld_size){0, 0};
	if (detector == NULL)
	{
		return DD_OK;
	}

	const dd_arena_mark mark = dd_arena_save(scratch);
	mug_face* buf = (mug_face*)dd_arena_array(scratch, MUG_MAX_FACES, sizeof(mug_face), _Alignof(mug_face));
	if (buf == NULL)
	{
		dd_arena_restore(scratch, mark);
		return DD_NO_MEMORY;
	}

	mug_detection detection;
	memset(&detection, 0, sizeof detection);
	const mug_slice_face slice = {buf, MUG_MAX_FACES};
	const dd_status st = mug_detect(detector, picture, options, scratch, slice, &detection, NULL);
	if (st != DD_OK)
	{
		dd_arena_restore(scratch, mark);
		return DD_OK;
	}

	out->extent.width = detection.shown.width;
	out->extent.height = detection.shown.height;

	if (detection.count > 0 && df_array_reserve(&out->faces, detection.count) != DD_OK)
	{
		dd_arena_restore(scratch, mark);
		return DD_NO_MEMORY;
	}

	for (size_t i = 0; i < detection.count; ++i)
	{
		const mug_face* f = &buf[i];
		df_faces_face* conv = (df_faces_face*)df_array_push(&out->faces);
		if (conv == NULL)
		{
			dd_arena_restore(scratch, mark);
			return DD_NO_MEMORY;
		}
		conv->bounds = (df_rectd){f->bounds.x, f->bounds.y, f->bounds.width, f->bounds.height};
		for (int k = 0; k < DF_FACES_LANDMARK_COUNT; ++k)
		{
			conv->marks.points[k] = (df_pointd){f->marks.points[k].x, f->marks.points[k].y};
		}
		conv->confidence = f->confidence;
	}

	dd_arena_restore(scratch, mark);
	return DD_OK;
}

dd_status df_faces_find(const mug_detector* detector, dd_arena* scratch, const df_image* surface,
                        const df_faces_tuning* t, df_faces_set* out)
{
	LD_CHECK(out != NULL);
	df_faces_set_init(out);
	if (t == NULL)
	{
		t = df_faces_defaults();
	}

	dd_image_view view;
	if (!libmug_view(surface, true, &view))
	{
		return DD_OK;
	}

	const mug_detect_options opts = detect_options_of(t);
	return detect_into_set(detector, scratch, &view, &opts, out);
}

bool df_faces_embed(const mug_embedder* embedder, dd_arena* scratch, const df_image* decoded, df_faces_landmarks marks,
                    df_faces_vector* result, const df_faces_tuning* t)
{
	LD_CHECK(result != NULL);
	if (t == NULL)
	{
		t = df_faces_defaults();
	}

	dd_image_view view;
	if (embedder == NULL || !libmug_view(decoded, false, &view))
	{
		return false;
	}

	mug_landmarks points;
	for (int i = 0; i < DF_FACES_LANDMARK_COUNT; ++i)
	{
		points.points[i].x = marks.points[i].x;
		points.points[i].y = marks.points[i].y;
	}

	return mug_embed(embedder, &view, points, t->max_outside, scratch,
	                 dd_slice_f32_make(result->v, DF_FACES_VECTOR_SIZE), NULL) == DD_OK;
}

uint32_t df_faces_model_id(void)
{
	uint32_t id = sys_atomic_load_u32(&shared_model_id);
	if (id != 0)
	{
		return id;
	}

	sys_mutex_lock_exclusive(&networks_mutex);
	id = sys_atomic_load_u32(&shared_model_id);
	if (id == 0)
	{
		const mug_network* yunet = take_network(&shared_yunet);
		const mug_network* sface = take_network(&shared_sface);
		const uint32_t pipeline_version = 1;
		id = mug_model_id(yunet, sface) ^ (pipeline_version * UINT32_C(0x9E3779B1));
		id = id == 0 ? 1u : id;
		sys_atomic_store_u32(&shared_model_id, id);
		if (yunet != NULL)
		{
			give_back_network(&shared_yunet);
		}
		if (sface != NULL)
		{
			give_back_network(&shared_sface);
		}
	}
	sys_mutex_unlock_exclusive(&networks_mutex);
	return id;
}

df_image* df_faces_cut_tile(const df_image* decoded, df_rectd upright_box, int32_t edge)
{
	if (decoded == NULL || decoded->pixels.pixels == NULL || decoded->pixels.width <= 0 ||
	    decoded->pixels.height <= 0 || edge < 1)
	{
		return NULL;
	}
	if (decoded->pixels.format != DD_PIXEL_BGRX8 && decoded->pixels.format != DD_PIXEL_BGRA8)
	{
		return NULL;
	}

	const ld_size extent = {decoded->pixels.width, decoded->pixels.height};
	const ld_size shown = df_faces_upright_extent(extent, decoded->orientation);
	const mug_affine from_upright_map = mug_upright_map(extent.width, extent.height, decoded->orientation);
	mug_affine from_upright;
	if (mug_affine_invert(from_upright_map, &from_upright) != DD_OK || shown.width < 1 || shown.height < 1)
	{
		return NULL;
	}

	const int32_t min_shown = df_min_i32(shown.width, shown.height);
	double side = (double)min_shown;
	double cx = (double)shown.width / 2.0;
	double cy = (double)shown.height / 2.0;

	if (df_rectd_has_area(upright_box))
	{
		const double bw = upright_box.width * (double)shown.width;
		const double bh = upright_box.height * (double)shown.height;
		side = (bw > bh ? bw : bh) * 1.6;
		side = df_clamp_f64(side, 2.0, (double)min_shown);
		cx = (upright_box.x + upright_box.width / 2.0) * (double)shown.width;
		cy = (upright_box.y + upright_box.height / 2.0) * (double)shown.height - side * 0.05;
		const double half = side / 2.0;
		const double max_cx = (double)shown.width - half;
		const double max_cy = (double)shown.height - half;
		cx = df_clamp_f64(cx, half, max_cx > half ? max_cx : half);
		cy = df_clamp_f64(cy, half, max_cy > half ? max_cy : half);
	}

	df_image* result = df_image_create(DD_PIXEL_BGRX8, edge, edge);
	if (result == NULL)
	{
		return NULL;
	}

	const int32_t last_x = extent.width - 1;
	const int32_t last_y = extent.height - 1;
	const double step = side / (double)edge;

	for (int32_t y = 0; y < edge; ++y)
	{
		uint8_t* out = result->pixels.pixels + (ptrdiff_t)y * result->pixels.stride;

		for (int32_t x = 0; x < edge; ++x, out += 4)
		{
			const mug_point src_pt = {cx - side / 2.0 + ((double)x + 0.5) * step - 0.5,
			                          cy - side / 2.0 + ((double)y + 0.5) * step - 0.5};
			const mug_point p = mug_affine_apply(from_upright, src_pt);
			const double px = df_clamp_f64(p.x, 0.0, (double)last_x);
			const double py = df_clamp_f64(p.y, 0.0, (double)last_y);
			const int32_t x0 = (int32_t)px;
			const int32_t y0 = (int32_t)py;
			const int32_t x1 = df_min_i32(x0 + 1, last_x);
			const int32_t y1 = df_min_i32(y0 + 1, last_y);
			const double fx = px - (double)x0;
			const double fy = py - (double)y0;

			const uint8_t* row0 = decoded->pixels.pixels + (ptrdiff_t)y0 * decoded->pixels.stride;
			const uint8_t* row1 = decoded->pixels.pixels + (ptrdiff_t)y1 * decoded->pixels.stride;
			const uint8_t* a = row0 + (size_t)x0 * 4;
			const uint8_t* b = row0 + (size_t)x1 * 4;
			const uint8_t* c = row1 + (size_t)x0 * 4;
			const uint8_t* d = row1 + (size_t)x1 * 4;

			for (int k = 0; k < 3; ++k)
			{
				const double top = (double)a[k] + (double)(b[k] - a[k]) * fx;
				const double bottom = (double)c[k] + (double)(d[k] - c[k]) * fx;
				const int32_t val = (int32_t)lround(top + (bottom - top) * fy);
				out[k] = (uint8_t)df_clamp_i32(val, 0, 255);
			}
			out[3] = 255;
		}
	}

	return result;
}

df_faces_quality df_faces_measure_quality(df_faces_landmarks marks)
{
	df_faces_quality q = {0.0, 0.0};
	const df_pointd left = marks.points[0];
	const df_pointd right = marks.points[1];
	const df_pointd nose = marks.points[2];
	const double ex = right.x - left.x;
	const double ey = right.y - left.y;
	const double distance = hypot(ex, ey);
	if (!(distance > 0.0))
	{
		return q;
	}

	const double mx = (left.x + right.x) / 2.0;
	const double my = (left.y + right.y) / 2.0;
	const double along = ((nose.x - mx) * ex + (nose.y - my) * ey) / (distance * distance);
	const double even = df_clamp_f64(1.0 - fabs(along) * 2.0, 0.0, 1.0);

	const double tilt = fabs(atan2(ey, ex));
	const double level = df_clamp_f64(1.0 - tilt / (FACES_PI / 4.0), 0.0, 1.0);

	q.eye_distance = distance;
	q.frontal = even * level;
	return q;
}

bool df_faces_is_good(df_faces_quality quality, int32_t confidence, const df_faces_tuning* t)
{
	if (t == NULL)
	{
		t = df_faces_defaults();
	}
	return quality.eye_distance >= t->good_eye_distance && quality.frontal >= t->good_frontal &&
	       confidence >= t->good_confidence;
}

bool df_faces_hash_eq(const df_faces_hash* a, const df_faces_hash* b)
{
	return a->scale == b->scale && memcmp(a->values, b->values, sizeof a->values) == 0;
}

df_faces_hash df_faces_quantize(const df_faces_vector* v)
{
	df_faces_hash result;
	memset(&result, 0, sizeof result);
	float largest = 0.0f;
	for (int i = 0; i < DF_FACES_VECTOR_SIZE; ++i)
	{
		const float av = fabsf(v->v[i]);
		if (av > largest)
		{
			largest = av;
		}
	}
	if (!(largest > 0.0f) || !isfinite(largest))
	{
		return result;
	}

	result.scale = largest / 127.0f;
	for (int i = 0; i < DF_FACES_VECTOR_SIZE; ++i)
	{
		const int32_t q = (int32_t)lround((double)v->v[i] / (double)result.scale);
		result.values[i] = (int8_t)df_clamp_i32(q, -127, 127);
	}
	return result;
}

int32_t df_faces_dot_values(const int8_t* a, const int8_t* b)
{
	int32_t dot = 0;
	for (int32_t i = 0; i < DF_FACES_VECTOR_SIZE; ++i)
	{
		dot += (int32_t)a[i] * (int32_t)b[i];
	}
	return dot;
}

float df_faces_similarity_hash(const df_faces_hash* a, const df_faces_hash* b)
{
	return (float)df_faces_dot_values(a->values, b->values) * a->scale * b->scale;
}

float df_faces_similarity_vector(const df_faces_vector* a, const df_faces_vector* b)
{
	float dot = 0.0f;
	for (int i = 0; i < DF_FACES_VECTOR_SIZE; ++i)
	{
		dot += a->v[i] * b->v[i];
	}
	return dot;
}

/* ---- The face record ----------------------------------------------------------------------------------------- */

enum
{
	RECORD_FORMAT = 1,
	RECORD_HEADER_LEN = 24,
	RECORD_FACE_STRIDE = 170,
	RECORD_FACE_STRIDE_LEAST = 166,
	RECORD_FROM_VIDEO = 1
};

static const double POSITION_SCALE = 16384.0;

static void judge_good(df_faces_found_face* f, const df_faces_tuning* t)
{
	const df_faces_quality measured = {(double)f->eye_distance, (double)f->frontal / 255.0};
	if (df_faces_is_good(measured, f->confidence, t))
	{
		f->flags |= (uint8_t)DF_FACES_FLAG_GOOD;
	}
	else
	{
		f->flags &= (uint8_t)~DF_FACES_FLAG_GOOD;
	}
}

void df_faces_found_face_init(df_faces_found_face* self)
{
	LD_CHECK(self != NULL);
	memset(self, 0, sizeof *self);
	df_array_init(&self->dismissed, sizeof(dd_string));
	df_array_init(&self->seen, sizeof(df_faces_time_span));
}

void df_faces_found_face_free(df_faces_found_face* self)
{
	LD_CHECK(self != NULL);
	df_array_free(&self->dismissed);
	df_array_free(&self->seen);
}

dd_status df_faces_found_face_copy(df_faces_found_face* dst, const df_faces_found_face* src)
{
	LD_CHECK(dst != NULL && src != NULL);
	df_faces_found_face_init(dst);
	dst->box = src->box;
	dst->marks = src->marks;
	dst->confidence = src->confidence;
	dst->frontal = src->frontal;
	dst->eye_distance = src->eye_distance;
	dst->flags = src->flags;
	dst->hash = src->hash;
	dst->time_ms = src->time_ms;
	if (df_array_copy(&dst->dismissed, &src->dismissed) != DD_OK || df_array_copy(&dst->seen, &src->seen) != DD_OK)
	{
		df_faces_found_face_free(dst);
		return DD_NO_MEMORY;
	}
	return DD_OK;
}

bool df_faces_found_face_eq(const df_faces_found_face* a, const df_faces_found_face* b)
{
	if (a->box.x != b->box.x || a->box.y != b->box.y || a->box.width != b->box.width ||
	    a->box.height != b->box.height || a->confidence != b->confidence || a->frontal != b->frontal ||
	    a->eye_distance != b->eye_distance || a->flags != b->flags || a->time_ms != b->time_ms ||
	    !df_faces_hash_eq(&a->hash, &b->hash))
	{
		return false;
	}
	for (int i = 0; i < DF_FACES_LANDMARK_COUNT; ++i)
	{
		if (a->marks.points[i].x != b->marks.points[i].x || a->marks.points[i].y != b->marks.points[i].y)
		{
			return false;
		}
	}
	if (a->dismissed.count != b->dismissed.count || a->seen.count != b->seen.count)
	{
		return false;
	}
	for (size_t i = 0; i < a->dismissed.count; ++i)
	{
		const dd_string* sa = (const dd_string*)df_array_at(&a->dismissed, i);
		const dd_string* sb = (const dd_string*)df_array_at(&b->dismissed, i);
		if (!dd_string_eq(*sa, *sb))
		{
			return false;
		}
	}
	for (size_t i = 0; i < a->seen.count; ++i)
	{
		const df_faces_time_span* ta = (const df_faces_time_span*)df_array_at(&a->seen, i);
		const df_faces_time_span* tb = (const df_faces_time_span*)df_array_at(&b->seen, i);
		if (ta->start != tb->start || ta->end != tb->end)
		{
			return false;
		}
	}
	return true;
}

void df_faces_record_init(df_faces_record* self)
{
	LD_CHECK(self != NULL);
	memset(self, 0, sizeof *self);
	self->status = DF_FACES_RECORD_READ;
	self->detection_revision = DF_FACES_DETECTION_REVISION;
	df_array_init(&self->faces, sizeof(df_faces_found_face));
}

void df_faces_record_free(df_faces_record* self)
{
	LD_CHECK(self != NULL);
	for (size_t i = 0; i < self->faces.count; ++i)
	{
		df_faces_found_face_free((df_faces_found_face*)df_array_at(&self->faces, i));
	}
	df_array_free(&self->faces);
}

dd_status df_faces_record_copy(df_faces_record* dst, const df_faces_record* src)
{
	LD_CHECK(dst != NULL && src != NULL);
	df_faces_record_init(dst);
	dst->model = src->model;
	dst->stamp = src->stamp;
	dst->extent = src->extent;
	dst->status = src->status;
	dst->detection_revision = src->detection_revision;
	dst->video = src->video;

	if (src->faces.count > 0 && df_array_reserve(&dst->faces, src->faces.count) != DD_OK)
	{
		return DD_NO_MEMORY;
	}

	for (size_t i = 0; i < src->faces.count; ++i)
	{
		df_faces_found_face* slot = (df_faces_found_face*)df_array_push(&dst->faces);
		if (slot == NULL ||
		    df_faces_found_face_copy(slot, (const df_faces_found_face*)df_array_at(&src->faces, i)) != DD_OK)
		{
			df_faces_record_free(dst);
			return DD_NO_MEMORY;
		}
	}
	return DD_OK;
}

bool df_faces_record_eq(const df_faces_record* a, const df_faces_record* b)
{
	if (a->model != b->model || a->stamp != b->stamp || a->extent.width != b->extent.width ||
	    a->extent.height != b->extent.height || a->status != b->status ||
	    a->detection_revision != b->detection_revision || a->video != b->video || a->faces.count != b->faces.count)
	{
		return false;
	}
	for (size_t i = 0; i < a->faces.count; ++i)
	{
		if (!df_faces_found_face_eq((const df_faces_found_face*)df_array_at(&a->faces, i),
		                            (const df_faces_found_face*)df_array_at(&b->faces, i)))
		{
			return false;
		}
	}
	return true;
}

static uint16_t encode_position(double v)
{
	const int32_t clamped = df_clamp_i32((int32_t)lround(v * POSITION_SCALE), -32768, 32767);
	return (uint16_t)(int16_t)clamped;
}

static double decode_position(dd_reader* r)
{
	return (double)(int16_t)dd_read_u16le(r) / POSITION_SCALE;
}

dd_status df_faces_pack_record(const df_faces_record* record, df_array* out_bytes)
{
	LD_CHECK(record != NULL && out_bytes != NULL);
	df_array_clear(out_bytes);

	const size_t count = df_min_size(record->faces.count, UINT8_MAX);
	const dd_status res_st = df_array_reserve(out_bytes, RECORD_HEADER_LEN + count * RECORD_FACE_STRIDE + 8);
	if (res_st != DD_OK)
	{
		return res_st;
	}

	uint8_t hdr[RECORD_HEADER_LEN];
	dd_writer hw = dd_writer_make(dd_slice_u8_make(hdr, sizeof hdr));
	dd_write_u8(&hw, RECORD_FORMAT);
	dd_write_u8(&hw, RECORD_HEADER_LEN);
	dd_write_u8(&hw, RECORD_FACE_STRIDE);
	dd_write_u8(&hw, (uint8_t)count);
	dd_write_u32le(&hw, record->model);
	dd_write_u64le(&hw, (uint64_t)record->stamp);
	dd_write_u16le(&hw, (uint16_t)df_clamp_i32(record->extent.width, 0, 65535));
	dd_write_u16le(&hw, (uint16_t)df_clamp_i32(record->extent.height, 0, 65535));
	dd_write_u8(&hw, (uint8_t)record->status);
	dd_write_u8(&hw, record->detection_revision);
	dd_write_u16le(&hw, record->video ? (uint16_t)RECORD_FROM_VIDEO : (uint16_t)0);

	if (df_array_append(out_bytes, dd_writer_written(&hw)) != DD_OK)
	{
		return DD_NO_MEMORY;
	}

	size_t dismissals = 0;
	size_t spans = 0;

	for (size_t i = 0; i < count; ++i)
	{
		const df_faces_found_face* f = (const df_faces_found_face*)df_array_at(&record->faces, i);
		uint8_t fbuf[RECORD_FACE_STRIDE];
		dd_writer fw = dd_writer_make(dd_slice_u8_make(fbuf, sizeof fbuf));

		dd_write_u16le(&fw, encode_position(f->box.x));
		dd_write_u16le(&fw, encode_position(f->box.y));
		dd_write_u16le(&fw, encode_position(f->box.width));
		dd_write_u16le(&fw, encode_position(f->box.height));
		for (int k = 0; k < DF_FACES_LANDMARK_COUNT; ++k)
		{
			dd_write_u16le(&fw, encode_position(f->marks.points[k].x));
			dd_write_u16le(&fw, encode_position(f->marks.points[k].y));
		}
		dd_write_u8(&fw, f->confidence);
		dd_write_u8(&fw, f->frontal);
		dd_write_u16le(&fw, f->eye_distance);
		dd_write_u8(&fw, f->flags);
		dd_write_u8(&fw, 0);
		uint32_t scale_bits = 0;
		memcpy(&scale_bits, &f->hash.scale, sizeof scale_bits);
		dd_write_u32le(&fw, scale_bits);
		for (int k = 0; k < DF_FACES_VECTOR_SIZE; ++k)
		{
			dd_write_u8(&fw, (uint8_t)f->hash.values[k]);
		}
		dd_write_u32le(&fw, f->time_ms);

		if (df_array_append(out_bytes, dd_writer_written(&fw)) != DD_OK)
		{
			return DD_NO_MEMORY;
		}
		dismissals += df_min_size(f->dismissed.count, UINT8_MAX);
		spans += f->seen.count;
	}

	uint8_t cnt2[2];
	dd_writer cw = dd_writer_make(dd_slice_u8_make(cnt2, sizeof cnt2));
	dd_write_u16le(&cw, (uint16_t)df_min_size(dismissals, UINT16_MAX));
	if (df_array_append(out_bytes, dd_writer_written(&cw)) != DD_OK)
	{
		return DD_NO_MEMORY;
	}

	size_t written = 0;
	for (size_t i = 0; i < count; ++i)
	{
		const df_faces_found_face* f = (const df_faces_found_face*)df_array_at(&record->faces, i);
		for (size_t k = 0; k < f->dismissed.count && k < UINT8_MAX && written < UINT16_MAX; ++k, ++written)
		{
			const dd_string full = *(const dd_string*)df_array_at(&f->dismissed, k);
			const dd_string name = dd_string_make(full.p, df_min_size(full.len, 255));
			uint8_t dh[2] = {(uint8_t)i, (uint8_t)name.len};
			if (df_array_append(out_bytes, dd_view_u8_make(dh, 2)) != DD_OK ||
			    (name.len > 0 && df_array_append(out_bytes, dd_string_bytes(name)) != DD_OK))
			{
				return DD_NO_MEMORY;
			}
		}
	}

	if (spans > 0)
	{
		const size_t kept = df_min_size(spans, UINT16_MAX);
		dd_writer sw = dd_writer_make(dd_slice_u8_make(cnt2, sizeof cnt2));
		dd_write_u16le(&sw, (uint16_t)kept);
		if (df_array_append(out_bytes, dd_writer_written(&sw)) != DD_OK)
		{
			return DD_NO_MEMORY;
		}

		size_t put = 0;
		for (size_t i = 0; i < count; ++i)
		{
			const df_faces_found_face* f = (const df_faces_found_face*)df_array_at(&record->faces, i);
			for (size_t k = 0; k < f->seen.count; ++k)
			{
				if (put++ == kept)
				{
					break;
				}
				const df_faces_time_span* s = (const df_faces_time_span*)df_array_at(&f->seen, k);
				uint8_t sb[9];
				dd_writer spw = dd_writer_make(dd_slice_u8_make(sb, sizeof sb));
				dd_write_u8(&spw, (uint8_t)i);
				dd_write_u32le(&spw, s->start);
				dd_write_u32le(&spw, s->end);
				if (df_array_append(out_bytes, dd_writer_written(&spw)) != DD_OK)
				{
					return DD_NO_MEMORY;
				}
			}
		}
	}

	return DD_OK;
}

dd_status df_faces_unpack_record(dd_view_u8 data, df_faces_record* out)
{
	LD_CHECK(out != NULL);
	df_faces_record_init(out);

	dd_reader r = dd_reader_make(data);
	if (dd_reader_left(&r) < 4)
	{
		return DD_MALFORMED;
	}

	const uint8_t format = dd_read_u8(&r);
	const uint8_t header_len = dd_read_u8(&r);
	const uint8_t stride = dd_read_u8(&r);
	const uint8_t count = dd_read_u8(&r);

	if (format != RECORD_FORMAT || header_len < RECORD_HEADER_LEN || stride < RECORD_FACE_STRIDE_LEAST)
	{
		return DD_MALFORMED;
	}
	if (dd_reader_left(&r) < (size_t)(header_len - 4) + (size_t)count * (size_t)stride + 2)
	{
		return DD_MALFORMED;
	}

	out->model = dd_read_u32le(&r);
	out->stamp = (int64_t)dd_read_u64le(&r);
	out->extent.width = (int32_t)dd_read_u16le(&r);
	out->extent.height = (int32_t)dd_read_u16le(&r);
	const uint8_t raw_status = dd_read_u8(&r);
	out->status = raw_status == (uint8_t)DF_FACES_RECORD_UNDECODABLE ? DF_FACES_RECORD_UNDECODABLE
	                                                                 : DF_FACES_RECORD_READ;
	out->detection_revision = dd_read_u8(&r);
	out->video = (dd_read_u16le(&r) & RECORD_FROM_VIDEO) != 0;
	dd_read_seek(&r, header_len);

	if (count > 0 && df_array_reserve(&out->faces, count) != DD_OK)
	{
		df_faces_record_free(out);
		return DD_NO_MEMORY;
	}

	for (uint8_t i = 0; i < count; ++i)
	{
		df_faces_found_face* f = (df_faces_found_face*)df_array_push(&out->faces);
		if (f == NULL)
		{
			df_faces_record_free(out);
			return DD_NO_MEMORY;
		}
		df_faces_found_face_init(f);

		const size_t start = r.pos;
		f->box.x = decode_position(&r);
		f->box.y = decode_position(&r);
		f->box.width = decode_position(&r);
		f->box.height = decode_position(&r);
		for (int k = 0; k < DF_FACES_LANDMARK_COUNT; ++k)
		{
			f->marks.points[k].x = decode_position(&r);
			f->marks.points[k].y = decode_position(&r);
		}
		f->confidence = dd_read_u8(&r);
		f->frontal = dd_read_u8(&r);
		f->eye_distance = dd_read_u16le(&r);
		f->flags = dd_read_u8(&r);
		judge_good(f, df_faces_defaults());
		(void)dd_read_u8(&r);

		const uint32_t scale_bits = dd_read_u32le(&r);
		memcpy(&f->hash.scale, &scale_bits, sizeof f->hash.scale);
		for (int k = 0; k < DF_FACES_VECTOR_SIZE; ++k)
		{
			f->hash.values[k] = (int8_t)dd_read_u8(&r);
		}
		if (!isfinite(f->hash.scale) || f->hash.scale < 0.0f)
		{
			memset(&f->hash, 0, sizeof f->hash);
		}
		if (stride >= RECORD_FACE_STRIDE)
		{
			f->time_ms = dd_read_u32le(&r);
		}
		dd_read_seek(&r, start + stride);
	}

	const uint16_t dismissals = dd_read_u16le(&r);
	for (uint16_t i = 0; i < dismissals; ++i)
	{
		if (dd_reader_left(&r) < 2)
		{
			df_faces_record_free(out);
			return DD_MALFORMED;
		}
		const uint8_t face = dd_read_u8(&r);
		const uint8_t len = dd_read_u8(&r);
		if (dd_reader_left(&r) < len || face >= out->faces.count)
		{
			df_faces_record_free(out);
			return DD_MALFORMED;
		}
		const dd_view_u8 nb = dd_read_bytes(&r, len);
		df_faces_found_face* target = (df_faces_found_face*)df_array_at(&out->faces, face);
		dd_string* slot = (dd_string*)df_array_push(&target->dismissed);
		if (slot == NULL)
		{
			df_faces_record_free(out);
			return DD_NO_MEMORY;
		}
		*slot = df_intern(dd_string_of_bytes(nb));
	}

	if (dd_reader_left(&r) >= 2)
	{
		const uint16_t spans = dd_read_u16le(&r);
		const size_t span_len = 9;
		if (dd_reader_left(&r) < (size_t)spans * span_len)
		{
			df_faces_record_free(out);
			return DD_MALFORMED;
		}
		for (uint16_t i = 0; i < spans; ++i)
		{
			const uint8_t face = dd_read_u8(&r);
			const uint32_t from = dd_read_u32le(&r);
			const uint32_t to = dd_read_u32le(&r);
			if (face >= out->faces.count || to < from)
			{
				df_faces_record_free(out);
				return DD_MALFORMED;
			}
			df_faces_found_face* target = (df_faces_found_face*)df_array_at(&out->faces, face);
			df_faces_time_span* slot = (df_faces_time_span*)df_array_push(&target->seen);
			if (slot == NULL)
			{
				df_faces_record_free(out);
				return DD_NO_MEMORY;
			}
			slot->start = from;
			slot->end = to;
		}
	}

	return DD_OK;
}

void df_faces_turn_record(df_faces_record* record, dd_orientation from, dd_orientation to)
{
	LD_CHECK(record != NULL);
	const ld_size stored = df_faces_upright_extent(record->extent, from);
	record->extent = df_faces_upright_extent(stored, to);

	for (size_t i = 0; i < record->faces.count; ++i)
	{
		df_faces_found_face* f = (df_faces_found_face*)df_array_at(&record->faces, i);
		const df_pointd tl = upright_point(stored_point((df_pointd){f->box.x, f->box.y}, from), to);
		const df_pointd br = upright_point(stored_point((df_pointd){f->box.x + f->box.width, f->box.y + f->box.height},
		                                                from),
		                                   to);
		f->box = span_of(tl, br);
		for (int k = 0; k < DF_FACES_LANDMARK_COUNT; ++k)
		{
			f->marks.points[k] = upright_point(stored_point(f->marks.points[k], from), to);
		}
	}
}

/* ---- Reading a picture --------------------------------------------------------------------------------------- */

double df_faces_region_overlap(df_rectd face_box, df_rectd region)
{
	const double fr = face_box.x + face_box.width;
	const double fb = face_box.y + face_box.height;
	const double rr = region.x + region.width;
	const double rb = region.y + region.height;
	const double width = (fr < rr ? fr : rr) - (face_box.x > region.x ? face_box.x : region.x);
	const double height = (fb < rb ? fb : rb) - (face_box.y > region.y ? face_box.y : region.y);
	if (width <= 0.0 || height <= 0.0)
	{
		return 0.0;
	}

	const double intersection = width * height;
	const double face_area = face_box.width * face_box.height;
	const double region_area = region.width * region.height;
	if (face_area <= 0.0 || region_area <= 0.0)
	{
		return 0.0;
	}

	const double union_share = intersection / (face_area + region_area - intersection);
	const double held = intersection / face_area;
	if (union_share >= 0.3)
	{
		return union_share;
	}
	if (held >= 0.6 && region_area <= face_area * 6.0)
	{
		return union_share + 0.01;
	}
	return 0.0;
}

typedef struct region_candidate
{
	double overlap;
	int32_t region;
	int32_t face;
} region_candidate;

static int32_t compare_region_candidate(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const region_candidate* ca = (const region_candidate*)a;
	const region_candidate* cb = (const region_candidate*)b;
	if (ca->overlap > cb->overlap)
	{
		return -1;
	}
	if (ca->overlap < cb->overlap)
	{
		return 1;
	}
	return 0;
}

dd_status df_faces_match_regions(df_faces_named_region_view regions, df_faces_found_face_view faces,
                                 df_array* out_indices)
{
	LD_CHECK(out_indices != NULL);
	df_array_clear(out_indices);

	df_array candidates;
	df_array_init(&candidates, sizeof(region_candidate));

	for (int32_t r = 0; r < (int32_t)regions.len; ++r)
	{
		if (!df_faces_named_region_has_area(&regions.p[r]))
		{
			continue;
		}
		for (int32_t f = 0; f < (int32_t)faces.len; ++f)
		{
			const double overlap = df_faces_region_overlap(faces.p[f].box, regions.p[r].area);
			if (overlap > 0.0)
			{
				region_candidate* c = (region_candidate*)df_array_push(&candidates);
				if (c == NULL)
				{
					df_array_free(&candidates);
					return DD_NO_MEMORY;
				}
				c->overlap = overlap;
				c->region = r;
				c->face = f;
			}
		}
	}

	if (candidates.count > 1 && df_array_sort(&candidates, compare_region_candidate, NULL) != DD_OK)
	{
		df_array_free(&candidates);
		return DD_NO_MEMORY;
	}

	if (regions.len > 0 && df_array_reserve(out_indices, regions.len) != DD_OK)
	{
		df_array_free(&candidates);
		return DD_NO_MEMORY;
	}
	for (size_t i = 0; i < regions.len; ++i)
	{
		int32_t* slot = (int32_t*)df_array_push(out_indices);
		*slot = -1;
	}

	df_array taken;
	df_array_init(&taken, sizeof(uint8_t));
	if (faces.len > 0 && df_array_reserve(&taken, faces.len) != DD_OK)
	{
		df_array_free(&candidates);
		df_array_free(&taken);
		return DD_NO_MEMORY;
	}
	for (size_t i = 0; i < faces.len; ++i)
	{
		uint8_t* slot = (uint8_t*)df_array_push(&taken);
		*slot = 0;
	}

	int32_t* res_p = (int32_t*)out_indices->p;
	uint8_t* taken_p = taken.p;

	for (size_t i = 0; i < candidates.count; ++i)
	{
		const region_candidate* c = (const region_candidate*)df_array_at(&candidates, i);
		if (res_p[c->region] >= 0 || taken_p[c->face] != 0)
		{
			continue;
		}
		res_p[c->region] = c->face;
		taken_p[c->face] = 1;
	}

	df_array_free(&candidates);
	df_array_free(&taken);
	return DD_OK;
}

dd_status df_faces_carry_marks(const df_faces_record* from, df_faces_record* to)
{
	LD_CHECK(from != NULL && to != NULL);
	df_array places;
	df_array_init(&places, sizeof(df_faces_named_region));

	for (size_t i = 0; i < from->faces.count; ++i)
	{
		const df_faces_found_face* f = (const df_faces_found_face*)df_array_at(&from->faces, i);
		df_faces_named_region* r = (df_faces_named_region*)df_array_push(&places);
		if (r == NULL)
		{
			df_array_free(&places);
			return DD_NO_MEMORY;
		}
		r->area = f->box;
	}

	df_array matched;
	df_array_init(&matched, sizeof(int32_t));
	const df_faces_named_region_view pv = {(const df_faces_named_region*)places.p, places.count};
	const df_faces_found_face_view fv = {(const df_faces_found_face*)to->faces.p, to->faces.count};
	dd_status st = df_faces_match_regions(pv, fv, &matched);
	df_array_free(&places);
	if (st != DD_OK)
	{
		df_array_free(&matched);
		return st;
	}

	for (size_t i = 0; i < matched.count; ++i)
	{
		const int32_t m = *(const int32_t*)df_array_at(&matched, i);
		if (m < 0)
		{
			continue;
		}
		const df_faces_found_face* was = (const df_faces_found_face*)df_array_at(&from->faces, i);
		df_faces_found_face* face = (df_faces_found_face*)df_array_at(&to->faces, (size_t)m);

		if (df_faces_found_face_is_hidden(was))
		{
			face->flags |= (uint8_t)DF_FACES_FLAG_HIDDEN;
		}

		for (size_t k = 0; k < was->dismissed.count; ++k)
		{
			const dd_string person = *(const dd_string*)df_array_at(&was->dismissed, k);
			bool exists = false;
			for (size_t j = 0; j < face->dismissed.count; ++j)
			{
				const dd_string existing = *(const dd_string*)df_array_at(&face->dismissed, j);
				if (txt_icmp(existing, person) == 0)
				{
					exists = true;
					break;
				}
			}
			if (!exists)
			{
				dd_string* slot = (dd_string*)df_array_push(&face->dismissed);
				if (slot == NULL)
				{
					df_array_free(&matched);
					return DD_NO_MEMORY;
				}
				*slot = person;
			}
		}
	}

	df_array_free(&matched);
	return DD_OK;
}

static df_faces_found_face measure_face(const mug_embedder* embedder, dd_arena* scratch, const df_image* decoded,
                                        const df_faces_face* f, ld_size extent, const df_faces_tuning* t)
{
	df_faces_found_face result;
	df_faces_found_face_init(&result);

	const double sx = 1.0 / (double)df_max_i32(1, extent.width);
	const double sy = 1.0 / (double)df_max_i32(1, extent.height);
	result.box = (df_rectd){f->bounds.x * sx, f->bounds.y * sy, f->bounds.width * sx, f->bounds.height * sy};
	for (int i = 0; i < DF_FACES_LANDMARK_COUNT; ++i)
	{
		result.marks.points[i] = (df_pointd){f->marks.points[i].x * sx, f->marks.points[i].y * sy};
	}

	const df_faces_quality quality = df_faces_measure_quality(f->marks);
	result.confidence = (uint8_t)df_clamp_i32(f->confidence, 0, 100);
	result.frontal = (uint8_t)df_clamp_i32((int32_t)lround(quality.frontal * 255.0), 0, 255);
	result.eye_distance = (uint16_t)df_clamp_i32((int32_t)lround(quality.eye_distance), 0, 65535);
	judge_good(&result, t);

	df_faces_vector v;
	if (df_faces_embed(embedder, scratch, decoded, f->marks, &v, t))
	{
		result.hash = df_faces_quantize(&v);
	}
	return result;
}

static bool stored_pixels(const df_image* decoded, df_rectd upright, ld_rect* out_px)
{
	const df_rectd stored = df_faces_to_stored(upright, decoded->orientation);
	const int32_t w = decoded->pixels.width;
	const int32_t h = decoded->pixels.height;
	out_px->left = df_clamp_i32((int32_t)floor(stored.x * (double)w), 0, w);
	out_px->top = df_clamp_i32((int32_t)floor(stored.y * (double)h), 0, h);
	out_px->right = df_clamp_i32((int32_t)ceil((stored.x + stored.width) * (double)w), 0, w);
	out_px->bottom = df_clamp_i32((int32_t)ceil((stored.y + stored.height) * (double)h), 0, h);
	return (out_px->right - out_px->left) >= 16 && (out_px->bottom - out_px->top) >= 16;
}

static dd_orientation reflected_orientation(dd_orientation o)
{
	switch (o)
	{
	case DD_ORIENTATION_NONE:
	case DD_ORIENTATION_TOP_LEFT: return DD_ORIENTATION_TOP_RIGHT;
	case DD_ORIENTATION_TOP_RIGHT: return DD_ORIENTATION_TOP_LEFT;
	case DD_ORIENTATION_BOTTOM_RIGHT: return DD_ORIENTATION_BOTTOM_LEFT;
	case DD_ORIENTATION_BOTTOM_LEFT: return DD_ORIENTATION_BOTTOM_RIGHT;
	case DD_ORIENTATION_LEFT_TOP: return DD_ORIENTATION_RIGHT_TOP;
	case DD_ORIENTATION_RIGHT_TOP: return DD_ORIENTATION_LEFT_TOP;
	case DD_ORIENTATION_RIGHT_BOTTOM: return DD_ORIENTATION_LEFT_BOTTOM;
	case DD_ORIENTATION_LEFT_BOTTOM: return DD_ORIENTATION_RIGHT_BOTTOM;
	}
	return DD_ORIENTATION_TOP_RIGHT;
}

static dd_status detect_mirrored(const mug_detector* detector, dd_arena* scratch, dd_image_view picture,
                                 const mug_detect_options* options, df_faces_set* out)
{
	df_faces_set_init(out);
	if (detector == NULL)
	{
		return DD_OK;
	}
	picture.orientation = reflected_orientation(picture.orientation);

	const dd_arena_mark mark = dd_arena_save(scratch);
	mug_face* buf = (mug_face*)dd_arena_array(scratch, MUG_MAX_FACES, sizeof(mug_face), _Alignof(mug_face));
	if (buf == NULL)
	{
		dd_arena_restore(scratch, mark);
		return DD_NO_MEMORY;
	}

	mug_detection detection;
	memset(&detection, 0, sizeof detection);
	const mug_slice_face slice = {buf, MUG_MAX_FACES};
	if (mug_detect(detector, &picture, options, scratch, slice, &detection, NULL) != DD_OK)
	{
		dd_arena_restore(scratch, mark);
		return DD_OK;
	}

	for (size_t i = 0; i < detection.count; ++i)
	{
		mug_face* f = &buf[i];
		f->bounds.x = (double)detection.shown.width - (f->bounds.x + f->bounds.width);
		for (int k = 0; k < MUG_LANDMARK_COUNT; ++k)
		{
			f->marks.points[k].x = (double)detection.shown.width - 1.0 - f->marks.points[k].x;
		}
		const mug_point tmp0 = f->marks.points[0];
		f->marks.points[0] = f->marks.points[1];
		f->marks.points[1] = tmp0;
		const mug_point tmp3 = f->marks.points[3];
		f->marks.points[3] = f->marks.points[4];
		f->marks.points[4] = tmp3;
	}

	mug_order_faces((mug_slice_face){buf, detection.count});
	out->extent = (ld_size){detection.shown.width, detection.shown.height};

	for (size_t i = 0; i < detection.count; ++i)
	{
		df_faces_face* conv = (df_faces_face*)df_array_push(&out->faces);
		if (conv == NULL)
		{
			dd_arena_restore(scratch, mark);
			df_faces_set_free(out);
			return DD_NO_MEMORY;
		}
		conv->bounds = (df_rectd){buf[i].bounds.x, buf[i].bounds.y, buf[i].bounds.width, buf[i].bounds.height};
		for (int k = 0; k < DF_FACES_LANDMARK_COUNT; ++k)
		{
			conv->marks.points[k] = (df_pointd){buf[i].marks.points[k].x, buf[i].marks.points[k].y};
		}
		conv->confidence = buf[i].confidence;
	}

	dd_arena_restore(scratch, mark);
	return DD_OK;
}

static double face_min_edge(const df_faces_face* f)
{
	return f->bounds.width < f->bounds.height ? f->bounds.width : f->bounds.height;
}

typedef struct face_area_ctx
{
	const df_faces_face* faces;
} face_area_ctx;

static int32_t compare_face_area_desc(void* ctx, const void* a, const void* b)
{
	const face_area_ctx* fc = (const face_area_ctx*)ctx;
	const size_t ia = *(const size_t*)a;
	const size_t ib = *(const size_t*)b;
	const double aa = fc->faces[ia].bounds.width * fc->faces[ia].bounds.height;
	const double ab = fc->faces[ib].bounds.width * fc->faces[ib].bounds.height;
	return aa > ab ? -1 : (aa < ab ? 1 : 0);
}

static int32_t compare_size_asc(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const size_t ia = *(const size_t*)a;
	const size_t ib = *(const size_t*)b;
	return ia < ib ? -1 : (ia > ib ? 1 : 0);
}

static bool overlaps_any_prior(const df_array* prior_faces, df_rectd box)
{
	for (size_t i = 0; i < prior_faces->count; ++i)
	{
		const df_faces_found_face* p = (const df_faces_found_face*)df_array_at(prior_faces, i);
		if (df_faces_region_overlap(box, p->box) > 0.0 || df_faces_region_overlap(p->box, box) > 0.0)
		{
			return true;
		}
	}
	return false;
}

dd_status df_faces_read_record(const mug_detector* detector, const mug_embedder* embedder, dd_arena* scratch,
                               const df_image* decoded, df_faces_named_region_view regions, const df_faces_tuning* t,
                               df_faces_record* out)
{
	LD_CHECK(out != NULL);
	df_faces_record_init(out);
	if (t == NULL)
	{
		t = df_faces_defaults();
	}
	out->model = df_faces_model_id();

	dd_image_view picture;
	const bool valid_packed = decoded != NULL &&
	                          (decoded->pixels.format == DD_PIXEL_BGRX8 || decoded->pixels.format == DD_PIXEL_BGRA8) &&
	                          libmug_view(decoded, false, &picture);
	if (!valid_packed)
	{
		out->status = DF_FACES_RECORD_UNDECODABLE;
		return DD_OK;
	}

	const mug_detect_options options = detect_options_of(t);
	mug_detect_options probe = options;
	probe.confidence = df_min_i32(options.confidence, 55);
	probe.min_face_edge = options.min_face_edge < 0.02 ? options.min_face_edge : 0.02;

	df_faces_set found;
	df_faces_set_init(&found);
	dd_status st = detect_into_set(detector, scratch, &picture, &probe, &found);
	if (st != DD_OK)
	{
		df_faces_set_free(&found);
		return st;
	}

	out->extent = found.extent;
	const int32_t short_edge = df_min_i32(found.extent.width, found.extent.height);
	const int32_t long_edge = df_max_i32(found.extent.width, found.extent.height);
	const double small = (double)short_edge * 0.08;

	bool distant = false;
	if (long_edge > options.edge)
	{
		for (size_t i = 0; i < found.faces.count; ++i)
		{
			const df_faces_face* f = (const df_faces_face*)df_array_at(&found.faces, i);
			if (face_min_edge(f) <= small)
			{
				distant = true;
				break;
			}
		}
	}

	for (size_t i = found.faces.count; i-- > 0;)
	{
		const df_faces_face* f = (const df_faces_face*)df_array_at(&found.faces, i);
		if (f->confidence < options.confidence || face_min_edge(f) < (double)short_edge * options.min_face_edge)
		{
			df_array_remove(&found.faces, i);
		}
	}

	bool close = false;
	for (size_t i = 0; i < found.faces.count; ++i)
	{
		const df_faces_face* f = (const df_faces_face*)df_array_at(&found.faces, i);
		if (face_min_edge(f) >= (double)short_edge * 0.15)
		{
			close = true;
			break;
		}
	}

	if (found.faces.count > (size_t)t->max_faces)
	{
		df_array order;
		df_array_init(&order, sizeof(size_t));
		for (size_t i = 0; i < found.faces.count; ++i)
		{
			size_t* slot = (size_t*)df_array_push(&order);
			*slot = i;
		}
		face_area_ctx fc = {(const df_faces_face*)found.faces.p};
		(void)df_array_sort(&order, compare_face_area_desc, &fc);
		order.count = (size_t)t->max_faces;
		(void)df_array_sort(&order, compare_size_asc, NULL);

		df_array kept;
		df_array_init(&kept, sizeof(df_faces_face));
		for (size_t i = 0; i < order.count; ++i)
		{
			const size_t idx = *(const size_t*)df_array_at(&order, i);
			df_faces_face* slot = (df_faces_face*)df_array_push(&kept);
			*slot = *(const df_faces_face*)df_array_at(&found.faces, idx);
		}
		df_array_free(&order);
		df_array_free(&found.faces);
		found.faces = kept;
	}

	for (size_t i = 0; i < found.faces.count; ++i)
	{
		const df_faces_face* f = (const df_faces_face*)df_array_at(&found.faces, i);
		df_faces_found_face* slot = (df_faces_found_face*)df_array_push(&out->faces);
		if (slot == NULL)
		{
			df_faces_set_free(&found);
			df_faces_record_free(out);
			return DD_NO_MEMORY;
		}
		*slot = measure_face(embedder, scratch, decoded, f, found.extent, t);
	}

	/* Recover faces missed by the first pass inside named regions. */
	df_array matched;
	df_array_init(&matched, sizeof(int32_t));
	const df_faces_found_face_view fv = {(const df_faces_found_face*)out->faces.p, out->faces.count};
	st = df_faces_match_regions(regions, fv, &matched);
	if (st != DD_OK)
	{
		df_array_free(&matched);
		df_faces_set_free(&found);
		df_faces_record_free(out);
		return st;
	}

	for (size_t r = 0; r < regions.len && out->faces.count < (size_t)t->max_faces; ++r)
	{
		const int32_t m = *(const int32_t*)df_array_at(&matched, r);
		if (m >= 0 || !df_faces_named_region_has_area(&regions.p[r]) || regions.p[r].name.len == 0)
		{
			continue;
		}

		const df_rectd area = regions.p[r].area;
		const double grow_x = area.width * 0.5;
		const double grow_y = area.height * 0.5;
		const double wx = area.x - grow_x > 0.0 ? area.x - grow_x : 0.0;
		const double wy = area.y - grow_y > 0.0 ? area.y - grow_y : 0.0;
		const double wr = (area.x + area.width + grow_x < 1.0 ? area.x + area.width + grow_x : 1.0);
		const double wb = (area.y + area.height + grow_y < 1.0 ? area.y + area.height + grow_y : 1.0);
		const df_rectd wider = {wx, wy, wr - wx, wb - wy};

		ld_rect stored_px;
		if (!stored_pixels(decoded, wider, &stored_px))
		{
			continue;
		}

		const dd_image_view part = mug_view_part(&picture, stored_px.left, stored_px.top,
		                                         stored_px.right - stored_px.left, stored_px.bottom - stored_px.top);
		df_faces_set within;
		df_faces_set_init(&within);
		const mug_detect_options part_opts = detect_options_of(t);
		st = detect_into_set(detector, scratch, &part, &part_opts, &within);
		if (st != DD_OK || within.faces.count == 0)
		{
			df_faces_set_free(&within);
			continue;
		}

		const double scale_x = wider.width * (double)found.extent.width / (double)df_max_i32(1, within.extent.width);
		const double scale_y = wider.height * (double)found.extent.height / (double)df_max_i32(1, within.extent.height);

		bool has_whole = false;
		df_faces_face whole;
		memset(&whole, 0, sizeof whole);

		for (size_t k = 0; k < within.faces.count; ++k)
		{
			const df_faces_face* cand = (const df_faces_face*)df_array_at(&within.faces, k);
			if (has_whole && whole.confidence >= cand->confidence)
			{
				continue;
			}
			df_faces_face f;
			f.confidence = cand->confidence;
			f.bounds = (df_rectd){wider.x * (double)found.extent.width + cand->bounds.x * scale_x,
			                      wider.y * (double)found.extent.height + cand->bounds.y * scale_y,
			                      cand->bounds.width * scale_x, cand->bounds.height * scale_y};
			const df_rectd box = {f.bounds.x / (double)found.extent.width, f.bounds.y / (double)found.extent.height,
			                      f.bounds.width / (double)found.extent.width,
			                      f.bounds.height / (double)found.extent.height};
			if (overlaps_any_prior(&out->faces, box))
			{
				continue;
			}
			for (int j = 0; j < DF_FACES_LANDMARK_COUNT; ++j)
			{
				f.marks.points[j] = (df_pointd){wider.x * (double)found.extent.width +
				                                    cand->marks.points[j].x * scale_x,
				                                wider.y * (double)found.extent.height +
				                                    cand->marks.points[j].y * scale_y};
			}
			whole = f;
			has_whole = true;
		}

		df_faces_set_free(&within);
		if (!has_whole)
		{
			continue;
		}

		df_faces_found_face measured = measure_face(embedder, scratch, decoded, &whole, found.extent, t);
		if (df_faces_region_overlap(measured.box, area) <= 0.0)
		{
			df_faces_found_face_free(&measured);
			continue;
		}
		measured.flags |= (uint8_t)DF_FACES_FLAG_IN_REGION;
		df_faces_found_face* slot = (df_faces_found_face*)df_array_push(&out->faces);
		if (slot == NULL)
		{
			df_faces_found_face_free(&measured);
			df_array_free(&matched);
			df_faces_set_free(&found);
			df_faces_record_free(out);
			return DD_NO_MEMORY;
		}
		*slot = measured;
	}

	df_array_free(&matched);

	if (options.edge > 0 && (distant || close) && out->faces.count < (size_t)t->max_faces)
	{
		mug_detect_options retry = options;
		retry.edge = distant ? (int32_t)df_mul_div(options.edge, 8, 5) : (int32_t)df_mul_div(options.edge, 3, 4);
		if (distant)
		{
			retry.min_face_edge = probe.min_face_edge;
		}

		df_faces_set mirrored;
		st = detect_mirrored(detector, scratch, picture, &retry, &mirrored);
		if (st == DD_OK)
		{
			for (size_t i = 0; i < mirrored.faces.count && out->faces.count < (size_t)t->max_faces; ++i)
			{
				const df_faces_face* f = (const df_faces_face*)df_array_at(&mirrored.faces, i);
				if (distant && face_min_edge(f) > small)
				{
					continue;
				}
				const df_rectd box = {f->bounds.x / (double)found.extent.width,
				                      f->bounds.y / (double)found.extent.height,
				                      f->bounds.width / (double)found.extent.width,
				                      f->bounds.height / (double)found.extent.height};
				if (overlaps_any_prior(&out->faces, box))
				{
					continue;
				}
				df_faces_found_face* slot = (df_faces_found_face*)df_array_push(&out->faces);
				if (slot == NULL)
				{
					df_faces_set_free(&mirrored);
					df_faces_set_free(&found);
					df_faces_record_free(out);
					return DD_NO_MEMORY;
				}
				*slot = measure_face(embedder, scratch, decoded, f, found.extent, t);
			}
		}
		df_faces_set_free(&mirrored);
	}

	df_faces_set_free(&found);
	return DD_OK;
}

/* ---- Reading a video ----------------------------------------------------------------------------------------- */

int32_t df_faces_read_video_slices(double length, df_faces_video_read_fn* read_fn, void* ctx, int32_t slices)
{
	LD_CHECK(read_fn != NULL);
	const double after = 0.002;
	int32_t taken = 0;
	int32_t slice = 0;
	double from = 0.0;

	while (taken < slices && slice < slices)
	{
		if (length > 0.0)
		{
			const double s = length * (double)slice / (double)slices;
			if (s > from)
			{
				from = s;
			}
		}
		double time = 0.0;
		if (!read_fn(ctx, from, &time))
		{
			break;
		}
		++taken;
		from = time + after > from ? time + after : from;
		if (length > 0.0)
		{
			const int32_t cur = (int32_t)floor(time / length * (double)slices);
			slice = (cur > slice ? cur : slice) + 1;
		}
		else
		{
			++slice;
		}
	}

	return taken;
}

static double clarity_of(const df_faces_found_face* f)
{
	return (df_faces_found_face_is_good(f) ? 1e6 : 0.0) +
	       (double)f->eye_distance * (0.5 + (double)f->frontal / 255.0) * ((double)f->confidence / 100.0);
}

static double shared_area(df_rectd a, df_rectd b)
{
	const double ar = a.x + a.width;
	const double ab = a.y + a.height;
	const double br = b.x + b.width;
	const double bb = b.y + b.height;
	const double width = (ar < br ? ar : br) - (a.x > b.x ? a.x : b.x);
	const double height = (ab < bb ? ab : bb) - (a.y > b.y ? a.y : b.y);
	if (width <= 0.0 || height <= 0.0)
	{
		return 0.0;
	}
	const double both = width * height;
	return both / (a.width * a.height + b.width * b.height - both);
}

static uint32_t to_ms(double seconds)
{
	const int64_t ms = llround(seconds * 1000.0);
	if (ms <= 0)
	{
		return 0;
	}
	if (ms >= (int64_t)UINT32_MAX)
	{
		return UINT32_MAX;
	}
	return (uint32_t)ms;
}

typedef struct video_sighting
{
	size_t frame;
	size_t face;
} video_sighting;

typedef struct video_person
{
	df_array seen; /* video_sighting */
	video_sighting clearest;
	double clarity;
} video_person;

typedef struct video_pairing
{
	size_t face;
	size_t person;
	float likeness;
} video_pairing;

static int32_t compare_frame_index_time(void* ctx, const void* a, const void* b)
{
	const df_faces_video_frame_view* frames = (const df_faces_video_frame_view*)ctx;
	const size_t ia = *(const size_t*)a;
	const size_t ib = *(const size_t*)b;
	return frames->p[ia].time < frames->p[ib].time ? -1 : (frames->p[ia].time > frames->p[ib].time ? 1 : 0);
}

static int32_t compare_pairing_desc(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const video_pairing* pa = (const video_pairing*)a;
	const video_pairing* pb = (const video_pairing*)b;
	return pa->likeness > pb->likeness ? -1 : (pa->likeness < pb->likeness ? 1 : 0);
}

static int32_t compare_person_clarity_desc(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const video_person* pa = (const video_person*)a;
	const video_person* pb = (const video_person*)b;
	return pa->clarity > pb->clarity ? -1 : (pa->clarity < pb->clarity ? 1 : 0);
}

static int32_t compare_person_clearest_asc(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const video_person* pa = (const video_person*)a;
	const video_person* pb = (const video_person*)b;
	if (pa->clearest.frame != pb->clearest.frame)
	{
		return pa->clearest.frame < pb->clearest.frame ? -1 : 1;
	}
	return pa->clearest.face < pb->clearest.face ? -1 : (pa->clearest.face > pb->clearest.face ? 1 : 0);
}

static void free_people(df_array* people)
{
	for (size_t i = 0; i < people->count; ++i)
	{
		video_person* p = (video_person*)df_array_at(people, i);
		df_array_free(&p->seen);
	}
	df_array_free(people);
}

dd_status df_faces_merge_video_frames(df_faces_video_frame_view frames, double length, const df_faces_tuning* t,
                                      df_faces_record* out)
{
	LD_CHECK(out != NULL);
	df_faces_record_init(out);
	if (t == NULL)
	{
		t = df_faces_defaults();
	}

	out->model = df_faces_model_id();
	out->video = true;

	df_array order;
	df_array_init(&order, sizeof(size_t));
	for (size_t i = 0; i < frames.len; ++i)
	{
		if (frames.p[i].found.status == DF_FACES_RECORD_READ)
		{
			size_t* slot = (size_t*)df_array_push(&order);
			if (slot == NULL)
			{
				df_array_free(&order);
				return DD_NO_MEMORY;
			}
			*slot = i;
		}
	}

	if (order.count == 0)
	{
		df_array_free(&order);
		out->status = DF_FACES_RECORD_UNDECODABLE;
		return DD_OK;
	}

	if (order.count > 1 && df_array_sort(&order, compare_frame_index_time, &frames) != DD_OK)
	{
		df_array_free(&order);
		return DD_NO_MEMORY;
	}

	const size_t first_idx = *(const size_t*)df_array_at(&order, 0);
	out->extent = frames.p[first_idx].found.extent;

	df_array people;
	df_array_init(&people, sizeof(video_person));

	for (size_t fi = 0; fi < order.count; ++fi)
	{
		const df_faces_video_frame* vf = &frames.p[*(const size_t*)df_array_at(&order, fi)];
		const df_array* faces = &vf->found.faces;

		df_array pairings;
		df_array_init(&pairings, sizeof(video_pairing));

		for (size_t k = 0; k < faces->count; ++k)
		{
			const df_faces_found_face* f = (const df_faces_found_face*)df_array_at(faces, k);
			if (df_faces_hash_is_empty(&f->hash))
			{
				continue;
			}

			for (size_t p = 0; p < people.count; ++p)
			{
				const video_person* person = (const video_person*)df_array_at(&people, p);
				const video_sighting* last = (const video_sighting*)df_array_last(&person->seen);
				const df_faces_video_frame* last_vf = &frames.p[*(const size_t*)df_array_at(&order, last->frame)];
				const df_faces_found_face* last_face = (const df_faces_found_face*)df_array_at(&last_vf->found.faces,
				                                                                               last->face);
				const bool nearby = (last->frame + 1 == fi) && (shared_area(last_face->box, f->box) >= 0.3);

				/* Likeness against clearest, first, and last 4 sightings. */
				float best = -1.0f;
				const df_faces_video_frame* c_vf = &frames
				                                        .p[*(const size_t*)df_array_at(&order, person->clearest.frame)];
				const df_faces_found_face* c_face = (const df_faces_found_face*)df_array_at(&c_vf->found.faces,
				                                                                            person->clearest.face);
				best = df_faces_similarity_hash(&c_face->hash, &f->hash);

				const video_sighting* first_s = (const video_sighting*)df_array_at(&person->seen, 0);
				const df_faces_video_frame* f_vf = &frames.p[*(const size_t*)df_array_at(&order, first_s->frame)];
				const df_faces_found_face* f_face = (const df_faces_found_face*)df_array_at(&f_vf->found.faces,
				                                                                            first_s->face);
				const float sim0 = df_faces_similarity_hash(&f_face->hash, &f->hash);
				if (sim0 > best)
				{
					best = sim0;
				}

				const size_t recent = df_min_size(person->seen.count, 4);
				for (size_t ri = person->seen.count - recent; ri < person->seen.count; ++ri)
				{
					const video_sighting* rs = (const video_sighting*)df_array_at(&person->seen, ri);
					const df_faces_video_frame* r_vf = &frames.p[*(const size_t*)df_array_at(&order, rs->frame)];
					const df_faces_found_face* r_face = (const df_faces_found_face*)df_array_at(&r_vf->found.faces,
					                                                                            rs->face);
					const float sim = df_faces_similarity_hash(&r_face->hash, &f->hash);
					if (sim > best)
					{
						best = sim;
					}
				}

				if (best >= (nearby ? t->video_nearby : t->video_same))
				{
					video_pairing* pr = (video_pairing*)df_array_push(&pairings);
					if (pr == NULL)
					{
						df_array_free(&pairings);
						free_people(&people);
						df_array_free(&order);
						return DD_NO_MEMORY;
					}
					pr->face = k;
					pr->person = p;
					pr->likeness = best;
				}
			}
		}

		if (pairings.count > 1 && df_array_sort(&pairings, compare_pairing_desc, NULL) != DD_OK)
		{
			df_array_free(&pairings);
			free_people(&people);
			df_array_free(&order);
			return DD_NO_MEMORY;
		}

		df_array placed;
		df_array taken;
		df_array_init(&placed, sizeof(uint8_t));
		df_array_init(&taken, sizeof(uint8_t));
		for (size_t k = 0; k < faces->count; ++k)
		{
			uint8_t* slot = (uint8_t*)df_array_push(&placed);
			if (slot == NULL)
			{
				df_array_free(&placed);
				df_array_free(&taken);
				df_array_free(&pairings);
				free_people(&people);
				df_array_free(&order);
				return DD_NO_MEMORY;
			}
			*slot = 0;
		}
		for (size_t p = 0; p < people.count; ++p)
		{
			uint8_t* slot = (uint8_t*)df_array_push(&taken);
			if (slot == NULL)
			{
				df_array_free(&placed);
				df_array_free(&taken);
				df_array_free(&pairings);
				free_people(&people);
				df_array_free(&order);
				return DD_NO_MEMORY;
			}
			*slot = 0;
		}

		for (size_t pi = 0; pi < pairings.count; ++pi)
		{
			const video_pairing* pr = (const video_pairing*)df_array_at(&pairings, pi);
			if (placed.p[pr->face] != 0 || taken.p[pr->person] != 0)
			{
				continue;
			}
			placed.p[pr->face] = 1;
			taken.p[pr->person] = 1;

			video_person* person = (video_person*)df_array_at(&people, pr->person);
			video_sighting* s = (video_sighting*)df_array_push(&person->seen);
			if (s == NULL)
			{
				df_array_free(&placed);
				df_array_free(&taken);
				df_array_free(&pairings);
				free_people(&people);
				df_array_free(&order);
				return DD_NO_MEMORY;
			}
			s->frame = fi;
			s->face = pr->face;

			const df_faces_found_face* f = (const df_faces_found_face*)df_array_at(faces, pr->face);
			const double c = clarity_of(f);
			if (c > person->clarity)
			{
				person->clarity = c;
				person->clearest = *s;
			}
		}

		df_array_free(&pairings);
		df_array_free(&taken);

		for (size_t k = 0; k < faces->count; ++k)
		{
			const df_faces_found_face* f = (const df_faces_found_face*)df_array_at(faces, k);
			if (placed.p[k] != 0 || df_faces_hash_is_empty(&f->hash))
			{
				continue;
			}
			video_person* person = (video_person*)df_array_push(&people);
			if (person == NULL)
			{
				df_array_free(&placed);
				free_people(&people);
				df_array_free(&order);
				return DD_NO_MEMORY;
			}
			df_array_init(&person->seen, sizeof(video_sighting));
			video_sighting* s = (video_sighting*)df_array_push(&person->seen);
			if (s == NULL)
			{
				df_array_free(&placed);
				free_people(&people);
				df_array_free(&order);
				return DD_NO_MEMORY;
			}
			s->frame = fi;
			s->face = k;
			person->clearest = *s;
			person->clarity = clarity_of(f);
		}

		df_array_free(&placed);
	}

	/* Drop single-frame unclear glimpses. */
	const double glimpse_s = 1.0;
	for (size_t i = people.count; i-- > 0;)
	{
		video_person* p = (video_person*)df_array_at(&people, i);
		const df_faces_video_frame* cvf = &frames.p[*(const size_t*)df_array_at(&order, p->clearest.frame)];
		const df_faces_found_face* cf = (const df_faces_found_face*)df_array_at(&cvf->found.faces, p->clearest.face);
		if (p->seen.count > 1 || df_faces_found_face_is_good(cf))
		{
			continue;
		}
		const size_t fi = ((const video_sighting*)df_array_at(&p->seen, 0))->frame;
		const double ft = frames.p[*(const size_t*)df_array_at(&order, fi)].time;
		const bool near_prev = fi > 0 &&
		                       fabs(frames.p[*(const size_t*)df_array_at(&order, fi - 1)].time - ft) <= glimpse_s;
		const bool near_next = fi + 1 < order.count &&
		                       fabs(frames.p[*(const size_t*)df_array_at(&order, fi + 1)].time - ft) <= glimpse_s;
		if (near_prev || near_next)
		{
			df_array_free(&p->seen);
			df_array_remove(&people, i);
		}
	}

	if (people.count > 1 && df_array_sort(&people, compare_person_clarity_desc, NULL) != DD_OK)
	{
		free_people(&people);
		df_array_free(&order);
		return DD_NO_MEMORY;
	}
	while (people.count > (size_t)t->max_faces)
	{
		video_person* last_p = (video_person*)df_array_last(&people);
		df_array_free(&last_p->seen);
		df_array_remove(&people, people.count - 1);
	}
	if (people.count > 1 && df_array_sort(&people, compare_person_clearest_asc, NULL) != DD_OK)
	{
		free_people(&people);
		df_array_free(&order);
		return DD_NO_MEMORY;
	}

	const double last_t = frames.p[*(const size_t*)df_array_last(&order)].time;
	const double ends = length > 0.0 ? length : last_t;

	for (size_t pi = 0; pi < people.count; ++pi)
	{
		const video_person* p = (const video_person*)df_array_at(&people, pi);
		const df_faces_video_frame* cvf = &frames.p[*(const size_t*)df_array_at(&order, p->clearest.frame)];
		const df_faces_found_face* cf = (const df_faces_found_face*)df_array_at(&cvf->found.faces, p->clearest.face);

		df_faces_found_face f;
		if (df_faces_found_face_copy(&f, cf) != DD_OK)
		{
			free_people(&people);
			df_array_free(&order);
			df_faces_record_free(out);
			return DD_NO_MEMORY;
		}
		f.time_ms = to_ms(cvf->time);

		size_t first = ((const video_sighting*)df_array_at(&p->seen, 0))->frame;
		size_t last = first;
		for (size_t i = 1; i <= p->seen.count; ++i)
		{
			const size_t cur = i < p->seen.count ? ((const video_sighting*)df_array_at(&p->seen, i))->frame : 0;
			if (i < p->seen.count && cur <= last + 2)
			{
				last = cur;
				continue;
			}

			const double from_t = first == 0 ? 0.0
			                                 : (frames.p[*(const size_t*)df_array_at(&order, first - 1)].time +
			                                    frames.p[*(const size_t*)df_array_at(&order, first)].time) /
			                                       2.0;
			const double last_ft = frames.p[*(const size_t*)df_array_at(&order, last)].time;
			const double to_t = last + 1 == order.count
			                        ? (ends > last_ft ? ends : last_ft)
			                        : (last_ft + frames.p[*(const size_t*)df_array_at(&order, last + 1)].time) / 2.0;

			df_faces_time_span* sp = (df_faces_time_span*)df_array_push(&f.seen);
			if (sp == NULL)
			{
				df_faces_found_face_free(&f);
				free_people(&people);
				df_array_free(&order);
				df_faces_record_free(out);
				return DD_NO_MEMORY;
			}
			sp->start = to_ms(from_t);
			sp->end = to_ms(to_t);

			if (i < p->seen.count)
			{
				first = cur;
				last = cur;
			}
		}

		df_faces_found_face* slot = (df_faces_found_face*)df_array_push(&out->faces);
		if (slot == NULL)
		{
			df_faces_found_face_free(&f);
			free_people(&people);
			df_array_free(&order);
			df_faces_record_free(out);
			return DD_NO_MEMORY;
		}
		*slot = f;
	}

	free_people(&people);
	df_array_free(&order);
	return DD_OK;
}
