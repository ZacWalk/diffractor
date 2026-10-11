// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Tests for faces (model_faces) - the face regions a picture's metadata names, turned upright and
// packed, and decoded pictures handed to libmug: over libfacedetection's sample photographs with Diffractor's
// tuning, in every orientation, from packed and planar decodes, reduced, over pictures with nobody in them and
// formats libmug does not read, and a face embedded alike from a turned decode. libmug's own tests hold its
// networks to libfacedetection's and OpenCV's. Then the face record and store, face terms, the face book with
// its database and CSV, finding people by confirmation, file names and resemblance, and reviewing faces.
// docs/faces.md owns the behaviour.

#include "app.h"
#include "df_async.h"
#include "df_base.h"
#include "files.h"
#include "libdesktop/draw/surface.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/sys/thread.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/sys/transfer.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/strings.h"
#include "model_db.h"
#include "model_db_faces.h"
#include "model_faces.h"
#include "model_faces_book.h"
#include "model_faces_groups.h"
#include "model_faces_search.h"
#include "model_index.h"
#include "model_locations.h"
#include "model_property.h"
#include "test.h"
#include "test_fixtures.h"
#include "test_runner.h"
#include "ui_view.h"

#include <math.h>
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Shared helpers ------------------------------------------------------------------------------------------ */

static bool windows_path_semantics(void)
{
	return sys_environment_facts_now().family == SYS_FAMILY_WINDOWS;
}

static bool case_insensitive_path_identity(void)
{
	const uint8_t fam = sys_environment_facts_now().family;
	return fam == SYS_FAMILY_WINDOWS || fam == SYS_FAMILY_MAC;
}

static dd_string combine_path(dd_string folder, dd_string name, dd_slice_u8 out)
{
	const char sep = windows_path_semantics() ? '\\' : '/';
	const int n = snprintf((char*)out.p, out.len, "%.*s%c%.*s", (int)folder.len, (const char*)folder.p, sep,
	                       (int)name.len, (const char*)name.p);
	if (n <= 0 || (size_t)n >= out.len)
	{
		return df_string_empty();
	}
	return dd_string_make(out.p, (size_t)n);
}

static dd_string intern_combine_path(dd_string folder, dd_string name)
{
	uint8_t buf[DF_PATH_CAP];
	return df_intern(combine_path(folder, name, dd_slice_of(buf, sizeof buf)));
}

/* libfacedetection's own sample photographs - the ones its Android demonstration finds faces in - read
   from the archive the build fetched, so that this repository keeps no photograph of a person. */
static dd_string face_sample(dd_string name, dd_slice_u8 out)
{
	uint8_t root_buf[DF_PATH_CAP];
	const dd_string root = df_test_facedetection_folder(dd_slice_of(root_buf, sizeof root_buf));
	const char sep = windows_path_semantics() ? '\\' : '/';
	const int n = snprintf((char*)out.p, out.len, "%.*s%cmobile%cAndroid%cFaceDetection%capp%csrc%cmain%cassets%c%.*s",
	                       (int)root.len, (const char*)root.p, sep, sep, sep, sep, sep, sep, sep, sep, (int)name.len,
	                       (const char*)name.p);
	if (n <= 0 || (size_t)n >= out.len)
	{
		return df_string_empty();
	}
	return dd_string_make(out.p, (size_t)n);
}

static df_image* decode_picture(dd_string path, bool planar, ld_size bound)
{
	df_array bytes;
	df_array_init(&bytes, sizeof(uint8_t));
	if (df_test_read_file(path, &bytes) != DD_OK)
	{
		df_array_free(&bytes);
		return NULL;
	}
	df_files ff;
	if (df_files_init(&ff) != DD_OK)
	{
		df_array_free(&bytes);
		return NULL;
	}
	df_image* img = df_files_bytes_to_surface(&ff, df_array_bytes(&bytes), bound, planar, DF_DECODE_INTENT_DISPLAY);
	df_files_free(&ff);
	df_array_free(&bytes);
	return img;
}

static draw_simple_transform transform_inv_of_orientation(dd_orientation o)
{
	const draw_simple_transform fwd = draw_orientation_transform(o);
	if (fwd == DRAW_SIMPLE_ROT_90)
	{
		return DRAW_SIMPLE_ROT_270;
	}
	if (fwd == DRAW_SIMPLE_ROT_270)
	{
		return DRAW_SIMPLE_ROT_90;
	}
	return fwd;
}

static df_image* transform_image(const df_image* src, draw_simple_transform tr, dd_orientation orientation)
{
	const dd_image_view sv = df_image_view(src);
	const int32_t w = draw_simple_transform_swaps(tr) ? sv.height : sv.width;
	const int32_t h = draw_simple_transform_swaps(tr) ? sv.width : sv.height;
	df_image* dst = df_image_create(sv.format, w, h);
	if (dst == NULL)
	{
		return NULL;
	}
	if (draw_surface_transform(sv, tr, dst->pixels) != DD_OK)
	{
		df_image_release(dst);
		return NULL;
	}
	dst->orientation = orientation;
	return dst;
}

static double box_overlap(df_rectd a, df_rectd b)
{
	const double a_right = a.x + a.width;
	const double b_right = b.x + b.width;
	const double a_bottom = a.y + a.height;
	const double b_bottom = b.y + b.height;
	const double width = (a_right < b_right ? a_right : b_right) - (a.x > b.x ? a.x : b.x);
	const double height = (a_bottom < b_bottom ? a_bottom : b_bottom) - (a.y > b.y ? a.y : b.y);
	if (width <= 0.0 || height <= 0.0)
	{
		return 0.0;
	}
	const double intersection = width * height;
	return intersection / (a.width * a.height + b.width * b.height - intersection);
}

static bool rectd_eq(df_rectd a, df_rectd b)
{
	return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
}

static bool rectd_contains(df_rectd r, df_pointd p)
{
	return p.x >= r.x && p.x <= r.x + r.width && p.y >= r.y && p.y <= r.y + r.height;
}

static void expect_same_area(dd_test* t, df_rectd expected, df_rectd actual, const char* what, double tolerance,
                             const char* file, int line)
{
	char msg[256];
	(void)snprintf(msg, sizeof msg, "%s: left", what);
	df_expect_near(t, expected.x, actual.x, tolerance, msg, file, line);
	(void)snprintf(msg, sizeof msg, "%s: top", what);
	df_expect_near(t, expected.y, actual.y, tolerance, msg, file, line);
	(void)snprintf(msg, sizeof msg, "%s: width", what);
	df_expect_near(t, expected.width, actual.width, tolerance, msg, file, line);
	(void)snprintf(msg, sizeof msg, "%s: height", what);
	df_expect_near(t, expected.height, actual.height, tolerance, msg, file, line);
}

static void expect_same_faces(dd_test* t, const df_faces_set* expected, const df_faces_set* actual, double tolerance,
                              const char* what, const char* file, int line)
{
	char msg[256];
	(void)snprintf(msg, sizeof msg, "%s: the same faces are found", what);
	df_expect_size_eq(t, expected->faces.count, actual->faces.count, msg, file, line);

	const size_t n = df_min_size(expected->faces.count, actual->faces.count);
	for (size_t i = 0; i < n; ++i)
	{
		const df_faces_face* e = df_array_at(&expected->faces, i);
		const df_faces_face* a = df_array_at(&actual->faces, i);
		(void)snprintf(msg, sizeof msg, "%s: box left", what);
		df_expect_near(t, e->bounds.x, a->bounds.x, tolerance, msg, file, line);
		(void)snprintf(msg, sizeof msg, "%s: box top", what);
		df_expect_near(t, e->bounds.y, a->bounds.y, tolerance, msg, file, line);
		(void)snprintf(msg, sizeof msg, "%s: box width", what);
		df_expect_near(t, e->bounds.width, a->bounds.width, tolerance, msg, file, line);
		(void)snprintf(msg, sizeof msg, "%s: box height", what);
		df_expect_near(t, e->bounds.height, a->bounds.height, tolerance, msg, file, line);

		for (int32_t m = 0; m < DF_FACES_LANDMARK_COUNT; ++m)
		{
			(void)snprintf(msg, sizeof msg, "%s: landmark x", what);
			df_expect_near(t, e->marks.points[m].x, a->marks.points[m].x, tolerance, msg, file, line);
			(void)snprintf(msg, sizeof msg, "%s: landmark y", what);
			df_expect_near(t, e->marks.points[m].y, a->marks.points[m].y, tolerance, msg, file, line);
		}
	}
}

/* Deterministic PRNG and normal variate for face vector helpers (Box-Muller). */
typedef struct test_rng
{
	uint32_t s;
} test_rng;

static uint32_t test_rng_u32(test_rng* r)
{
	uint32_t x = r->s;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	r->s = x != 0 ? x : 1u;
	return r->s;
}

static float test_rng_uniform01(test_rng* r)
{
	return (float)(test_rng_u32(r) & 0x00FFFFFFu) / 16777216.0f;
}

static float test_rng_normal(test_rng* r, float stddev)
{
	float u1 = test_rng_uniform01(r);
	if (u1 < 1e-6f)
	{
		u1 = 1e-6f;
	}
	const float u2 = test_rng_uniform01(r);
	const float mag = stddev * sqrtf(-2.0f * logf(u1));
	return mag * cosf(6.283185307f * u2);
}

/* A vector pointing mostly along one axis, so faces made from one axis resemble each other and no other. */
static df_faces_vector axis_vector(int32_t axis, float spread, int32_t seed)
{
	df_faces_vector v;
	memset(&v, 0, sizeof v);
	test_rng rng = {(uint32_t)(seed != 0 ? seed : 1)};
	for (size_t i = 0; i < DF_FACES_VECTOR_SIZE; ++i)
	{
		v.v[i] = test_rng_normal(&rng, spread);
	}
	v.v[axis] += 1.0f;
	float length = 0.0f;
	for (size_t i = 0; i < DF_FACES_VECTOR_SIZE; ++i)
	{
		length += v.v[i] * v.v[i];
	}
	const float inv = 1.0f / sqrtf(length);
	for (size_t i = 0; i < DF_FACES_VECTOR_SIZE; ++i)
	{
		v.v[i] *= inv;
	}
	return v;
}

static df_faces_found_face face_like(const df_faces_vector* v, df_rectd box, bool good)
{
	df_faces_found_face f;
	df_faces_found_face_init(&f);
	f.box = box;
	f.confidence = 95;
	f.frontal = 230;
	f.eye_distance = good ? 60 : 10;
	f.flags = good ? (uint8_t)DF_FACES_FLAG_GOOD : 0u;
	f.hash = df_faces_quantize(v);
	return f;
}

static df_faces_vector alike_to(const df_faces_vector* v, const df_faces_vector* other, float likeness)
{
	float along = 0.0f;
	for (size_t i = 0; i < DF_FACES_VECTOR_SIZE; ++i)
	{
		along += v->v[i] * other->v[i];
	}
	df_faces_vector away;
	float length = 0.0f;
	for (size_t i = 0; i < DF_FACES_VECTOR_SIZE; ++i)
	{
		away.v[i] = other->v[i] - along * v->v[i];
		length += away.v[i] * away.v[i];
	}
	df_faces_vector result;
	const float aside = sqrtf(1.0f - likeness * likeness) / sqrtf(length);
	for (size_t i = 0; i < DF_FACES_VECTOR_SIZE; ++i)
	{
		result.v[i] = likeness * v->v[i] + aside * away.v[i];
	}
	return result;
}

static void copy_fixture_file(dd_test* t, dd_string src_name, dd_string dst_path)
{
	uint8_t files_buf[DF_PATH_CAP];
	uint8_t src_buf[DF_PATH_CAP];
	const dd_string src_path = combine_path(df_test_files_folder(dd_slice_of(files_buf, sizeof files_buf)), src_name,
	                                        dd_slice_of(src_buf, sizeof src_buf));
	dd_arena scratch;
	dd_arena_init_growable(&scratch, df_alloc(), 65536);
	sys_transfer_result tr;
	memset(&tr, 0, sizeof tr);
	const dd_status st = sys_copy_file(src_path, dst_path, NULL, &scratch, &tr, NULL);
	dd_arena_free(&scratch);
	DD_EXPECT_OK(t, st);
}

/* ---- Tests 1..10 --------------------------------------------------------------------------------------------- */

static void should_turn_face_regions_upright_and_back(dd_test* t)
{
	/* A phone held upright: its sensor's first row is the picture's right-hand side, so an area near the
	   stored picture's top left is shown near its top right. */
	const df_rectd stored = {0.1, 0.2, 0.3, 0.1};
	expect_same_area(t, (df_rectd){0.7, 0.1, 0.1, 0.3}, df_faces_to_upright(stored, DD_ORIENTATION_RIGHT_TOP),
	                 "a quarter turn clockwise", 1e-6, __FILE__, __LINE__);
	expect_same_area(t, (df_rectd){0.2, 0.6, 0.1, 0.3}, df_faces_to_upright(stored, DD_ORIENTATION_LEFT_BOTTOM),
	                 "a quarter turn anticlockwise", 1e-6, __FILE__, __LINE__);
	expect_same_area(t, (df_rectd){0.6, 0.7, 0.3, 0.1}, df_faces_to_upright(stored, DD_ORIENTATION_BOTTOM_RIGHT),
	                 "a half turn", 1e-6, __FILE__, __LINE__);

	const dd_orientation orientations[] = {
		DD_ORIENTATION_TOP_LEFT, DD_ORIENTATION_TOP_RIGHT, DD_ORIENTATION_BOTTOM_RIGHT, DD_ORIENTATION_BOTTOM_LEFT,
		DD_ORIENTATION_LEFT_TOP, DD_ORIENTATION_RIGHT_TOP, DD_ORIENTATION_RIGHT_BOTTOM, DD_ORIENTATION_LEFT_BOTTOM,
	};
	for (size_t i = 0; i < sizeof orientations / sizeof orientations[0]; ++i)
	{
		const df_rectd turned = df_faces_to_upright(stored, orientations[i]);
		expect_same_area(t, stored, df_faces_to_stored(turned, orientations[i]), "turning back finds the stored area",
		                 1e-6, __FILE__, __LINE__);
	}
}

static void should_read_where_a_face_region_is_by_the_shape_it_was_measured_on(dd_test* t)
{
	const df_faces_stored_region stored[] = {
		{df_cs("Jane Doe"), true, {0.1, 0.2, 0.3, 0.1}},
		{df_cs("Ann Lee"), false, {0.0, 0.0, 0.0, 0.0}},
	};
	const df_faces_stored_region_view stored_view = {stored, 2};
	const ld_size landscape = {4000, 3000};

	/* Measured on the picture as stored, as the guidelines say, or with no dimensions at all: turned as the
	   picture is shown. */
	const ld_size applied_sizes[] = {{4000, 3000}, {2000, 1500}, {0, 0}};
	df_array upright;
	df_array_init(&upright, sizeof(df_faces_named_region));
	for (size_t i = 0; i < sizeof applied_sizes / sizeof applied_sizes[0]; ++i)
	{
		df_array_clear(&upright);
		DD_EXPECT_OK(t, df_faces_upright_regions(stored_view, applied_sizes[i], landscape, DD_ORIENTATION_RIGHT_TOP,
		                                         &upright));
		if (df_expect_size_eq(t, 2, upright.count, "every region is kept", __FILE__, __LINE__))
		{
			const df_faces_named_region* r0 = df_array_at(&upright, 0);
			const df_faces_named_region* r1 = df_array_at(&upright, 1);
			df_expect_text_ieq(t, df_cs("Jane Doe"), r0->name, "its name", __FILE__, __LINE__);
			expect_same_area(t, (df_rectd){0.7, 0.1, 0.1, 0.3}, r0->area, "an area measured as stored is turned", 1e-6,
			                 __FILE__, __LINE__);
			df_expect_bool_eq(t, false, df_faces_named_region_has_area(r1), "a name with no area has none", __FILE__,
			                  __LINE__);
		}
	}

	/* Measured on the picture as it is shown, a quarter turn from the stored shape: already upright. */
	df_array_clear(&upright);
	DD_EXPECT_OK(t, df_faces_upright_regions(stored_view, (ld_size){3000, 4000}, landscape, DD_ORIENTATION_RIGHT_TOP,
	                                         &upright));
	if (upright.count >= 1)
	{
		const df_faces_named_region* r0 = df_array_at(&upright, 0);
		expect_same_area(t, (df_rectd){0.1, 0.2, 0.3, 0.1}, r0->area, "an area measured upright is kept as it is", 1e-6,
		                 __FILE__, __LINE__);
	}

	/* Neither shape: the picture was cropped since, so the names stay and the areas go. */
	df_array_clear(&upright);
	DD_EXPECT_OK(t, df_faces_upright_regions(stored_view, (ld_size){4000, 2000}, landscape, DD_ORIENTATION_RIGHT_TOP,
	                                         &upright));
	if (upright.count >= 1)
	{
		const df_faces_named_region* r0 = df_array_at(&upright, 0);
		df_expect_text_ieq(t, df_cs("Jane Doe"), r0->name, "a cropped picture keeps its names", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, df_faces_named_region_has_area(r0), "but not areas that no longer fit it", __FILE__,
		                  __LINE__);
	}

	/* A square picture cannot tell the two apart, and reads as stored. */
	df_array_clear(&upright);
	DD_EXPECT_OK(t, df_faces_upright_regions(stored_view, (ld_size){1000, 1000}, (ld_size){1000, 1000},
	                                         DD_ORIENTATION_RIGHT_TOP, &upright));
	if (upright.count >= 1)
	{
		const df_faces_named_region* r0 = df_array_at(&upright, 0);
		expect_same_area(t, (df_rectd){0.7, 0.1, 0.1, 0.3}, r0->area, "a square picture's areas are turned", 1e-6,
		                 __FILE__, __LINE__);
	}
	df_array_free(&upright);
}

static void should_pack_face_regions_as_the_file_states_them(dd_test* t)
{
	/* As the file states them: on the picture as stored, measured on the dimensions it names. */
	const df_faces_stored_region stated[] = {
		{df_cs("Jane Doe"), true, {0.25, 0.5, 0.125, 0.25}},
		{df_cs(""), true, {0.0, 0.0, 1.0, 1.0}},
		{df_cs("Ann Lee"), false, {0.0, 0.0, 0.0, 0.0}},
		{df_cs("Past the edge"), true, {-0.1, 0.9, 0.3, 0.3}},
	};
	const df_faces_stored_region_view stated_view = {stated, 4};
	const ld_size landscape = {4000, 3000};
	const dd_string packed = df_faces_pack_regions(stated_view, landscape);
	const double tolerance = 1.0 / 16384.0;

	df_array unpacked;
	df_array_init(&unpacked, sizeof(df_faces_named_region));
	DD_EXPECT_OK(t, df_faces_unpack_regions(packed, landscape, DD_ORIENTATION_TOP_LEFT, &unpacked));
	if (df_expect_size_eq(t, 4, unpacked.count, "every region", __FILE__, __LINE__))
	{
		for (size_t i = 0; i < 3; ++i)
		{
			const df_faces_named_region* u = df_array_at(&unpacked, i);
			df_expect_text_ieq(t, stated[i].name, u->name, "the name", __FILE__, __LINE__);
			df_expect_bool_eq(t, stated[i].has_area, df_faces_named_region_has_area(u), "whether it has an area",
			                  __FILE__, __LINE__);
			if (stated[i].has_area)
			{
				expect_same_area(t, stated[i].area, u->area, "the area", tolerance, __FILE__, __LINE__);
			}
		}
		const df_faces_named_region* u3 = df_array_at(&unpacked, 3);
		expect_same_area(t, (df_rectd){0.0, 0.9, 0.2, 0.1}, u3->area, "an area past the picture is read to its edge",
		                 tolerance, __FILE__, __LINE__);
	}

	/* The judgment of a region's space is made as it is read, so the same packing read for a picture shown on its
	   side is turned with it, and one measured on a shape the picture no longer has keeps its names alone. */
	df_array_clear(&unpacked);
	DD_EXPECT_OK(t, df_faces_unpack_regions(packed, landscape, DD_ORIENTATION_RIGHT_TOP, &unpacked));
	if (unpacked.count >= 1)
	{
		const df_faces_named_region* u0 = df_array_at(&unpacked, 0);
		expect_same_area(t, df_faces_to_upright((df_rectd){0.25, 0.5, 0.125, 0.25}, DD_ORIENTATION_RIGHT_TOP), u0->area,
		                 "turned as the picture is shown", tolerance, __FILE__, __LINE__);
	}

	df_array_clear(&unpacked);
	DD_EXPECT_OK(t, df_faces_unpack_regions(df_faces_pack_regions(stated_view, (ld_size){4000, 2000}), landscape,
	                                        DD_ORIENTATION_RIGHT_TOP, &unpacked));
	if (df_expect_bool_eq(t, true, unpacked.count >= 1, "stale has regions", __FILE__, __LINE__))
	{
		const df_faces_named_region* u0 = df_array_at(&unpacked, 0);
		df_expect_text_ieq(t, df_cs("Jane Doe"), u0->name, "a cropped picture keeps its names", __FILE__, __LINE__);
		df_expect_bool_eq(t, false, df_faces_named_region_has_area(u0), "but not areas that no longer fit it", __FILE__,
		                  __LINE__);
	}

	/* A packing from before regions were kept as stated held them upright already, and reads as it is. */
	uint8_t upright_bytes[14] = {0x01, 0x04, 'J', 'a', 'n', 'e'};
	const uint16_t vals[4] = {0x4000, 0x8000, 0x2000, 0x4000};
	for (size_t i = 0; i < 4; ++i)
	{
		upright_bytes[6 + i * 2] = (uint8_t)(vals[i] & 0xffu);
		upright_bytes[6 + i * 2 + 1] = (uint8_t)(vals[i] >> 8);
	}
	df_array_clear(&unpacked);
	DD_EXPECT_OK(t, df_faces_unpack_regions(df_intern(dd_string_make(upright_bytes, sizeof upright_bytes)), landscape,
	                                        DD_ORIENTATION_RIGHT_TOP, &unpacked));
	if (df_expect_size_eq(t, 1, unpacked.count, "an earlier packing reads", __FILE__, __LINE__))
	{
		const df_faces_named_region* u0 = df_array_at(&unpacked, 0);
		expect_same_area(t, (df_rectd){0.25, 0.5, 0.125, 0.25}, u0->area, "as the upright area it held", tolerance,
		                 __FILE__, __LINE__);
	}

	/* A later release's packing - a longer header, and more to each region - is read for what this build knows. */
	df_array later;
	df_array_init(&later, sizeof(uint8_t));
	if (packed.len >= 11)
	{
		df_array_append(&later, dd_view_u8_make(packed.p, 11));
		later.p[1] = (uint8_t)(11 + 4);
		later.p[2] = (uint8_t)(8 + 2);
		for (int32_t k = 0; k < 4; ++k)
		{
			uint8_t* b = df_array_push(&later);
			if (b != NULL)
			{
				*b = 0xEE;
			}
		}
		for (size_t pos = 11; pos < packed.len;)
		{
			const size_t region_len = 1u + (size_t)packed.p[pos] + 8u;
			df_array_append(&later, dd_view_u8_make(packed.p + pos, region_len));
			for (int32_t k = 0; k < 2; ++k)
			{
				uint8_t* b = df_array_push(&later);
				if (b != NULL)
				{
					*b = 0xEE;
				}
			}
			pos += region_len;
		}
	}
	df_array_clear(&unpacked);
	DD_EXPECT_OK(t, df_faces_unpack_regions(df_intern(dd_string_make(later.p, later.count)), landscape,
	                                        DD_ORIENTATION_TOP_LEFT, &unpacked));
	df_array_free(&later);
	if (df_expect_size_eq(t, 4, unpacked.count, "a later packing reads", __FILE__, __LINE__))
	{
		const df_faces_named_region* u0 = df_array_at(&unpacked, 0);
		const df_faces_named_region* u3 = df_array_at(&unpacked, 3);
		expect_same_area(t, stated[0].area, u0->area, "its fields stepped over", tolerance, __FILE__, __LINE__);
		df_expect_text_ieq(t, stated[3].name, u3->name, "to the last region", __FILE__, __LINE__);
	}

	/* A name too long for its byte of length is cut at a character, not inside one. */
	uint8_t long_name[258];
	memset(long_name, 'a', 254);
	long_name[254] = 0xC3;
	long_name[255] = 0xA9;
	long_name[256] = 0xC3;
	long_name[257] = 0xA9;
	const df_faces_stored_region long_reg = {dd_string_make(long_name, sizeof long_name), false, {0.0, 0.0, 0.0, 0.0}};
	const df_faces_stored_region_view long_view = {&long_reg, 1};
	df_array_clear(&unpacked);
	DD_EXPECT_OK(t, df_faces_unpack_regions(df_faces_pack_regions(long_view, (ld_size){0, 0}), (ld_size){0, 0},
	                                        DD_ORIENTATION_TOP_LEFT, &unpacked));
	if (df_expect_size_eq(t, 1, unpacked.count, "long name unpacked", __FILE__, __LINE__))
	{
		const df_faces_named_region* u0 = df_array_at(&unpacked, 0);
		df_expect_size_eq(t, 254, u0->name.len, "a long name is cut before a split character", __FILE__, __LINE__);
	}

	const df_faces_stored_region_view empty_view = {NULL, 0};
	df_expect_bool_eq(t, true, df_faces_pack_regions(empty_view, landscape).len == 0, "no regions pack to nothing",
	                  __FILE__, __LINE__);

	df_array_clear(&unpacked);
	(void)df_faces_unpack_regions(df_cs("\x09garbage"), landscape, DD_ORIENTATION_TOP_LEFT, &unpacked);
	df_expect_size_eq(t, 0, unpacked.count, "a packing this build does not read unpacks to none", __FILE__, __LINE__);

	df_array_clear(&unpacked);
	(void)df_faces_unpack_regions(df_cs("\x01\x05Jane"), landscape, DD_ORIENTATION_TOP_LEFT, &unpacked);
	df_expect_size_eq(t, 0, unpacked.count, "nor does one cut short", __FILE__, __LINE__);

	df_array_clear(&unpacked);
	const dd_string short_packed = dd_string_make(packed.p, packed.len > 12 ? 12 : packed.len);
	(void)df_faces_unpack_regions(short_packed, landscape, DD_ORIENTATION_TOP_LEFT, &unpacked);
	df_expect_size_eq(t, 0, unpacked.count, "however it was packed", __FILE__, __LINE__);

	df_array_free(&unpacked);
}

static void should_read_the_people_a_pictures_metadata_names(dd_test* t)
{
	const char packet[] =
		"<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
		"<rdf:Description rdf:about=\"\" xmlns:mwg-rs=\"http://www.metadataworkinggroup.com/schemas/regions/\""
		" xmlns:stArea=\"http://ns.adobe.com/xmp/sType/Area#\" xmlns:stDim=\"http://ns.adobe.com/xap/1.0/sType/Dimensions#\""
		" xmlns:Iptc4xmpExt=\"http://iptc.org/std/Iptc4xmpExt/2008-02-29/\">"
		"<mwg-rs:Regions rdf:parseType=\"Resource\">"
		"<mwg-rs:AppliedToDimensions stDim:w=\"4000\" stDim:h=\"3000\" stDim:unit=\"pixel\"/>"
		"<mwg-rs:RegionList><rdf:Bag>"
		"<rdf:li rdf:parseType=\"Resource\"><mwg-rs:Name>Jane Doe</mwg-rs:Name><mwg-rs:Type>Face</mwg-rs:Type>"
		"<mwg-rs:Area stArea:x=\"0.25\" stArea:y=\"0.25\" stArea:w=\"0.3\" stArea:h=\"0.1\" stArea:unit=\"normalized\"/>"
		"</rdf:li></rdf:Bag></mwg-rs:RegionList></mwg-rs:Regions>"
		"<Iptc4xmpExt:PersonInImage><rdf:Bag><rdf:li>Ann Lee</rdf:li></rdf:Bag></Iptc4xmpExt:PersonInImage>"
		"</rdf:Description></rdf:RDF></x:xmpmeta>";

	/* A phone's portrait: stored on its side, at the dimensions the regions were measured on. */
	df_file_scan_result scanned;
	df_file_scan_result_init(&scanned);
	scanned.width = 4000;
	scanned.height = 3000;
	scanned.orientation = DD_ORIENTATION_RIGHT_TOP;
	scanned.has_xmp_packet = true;
	(void)df_array_append(&scanned.xmp_packet, dd_view_u8_make((const uint8_t*)packet, sizeof packet - 1));

	df_item_metadata md = df_item_metadata_empty();
	df_file_scan_result_to_props(&scanned, &md);

	dd_string people[8];
	size_t people_count = 0;
	(void)txt_str_split(df_interned_text(md.people), true, NULL, dd_slice_string_make(people, 8), &people_count);
	if (df_expect_size_eq(t, 2, people_count, "both people are named", __FILE__, __LINE__))
	{
		df_expect_text_ieq(t, df_cs("Jane Doe"), people[0], "the region's name", __FILE__, __LINE__);
		df_expect_text_ieq(t, df_cs("Ann Lee"), people[1], "and PersonInImage's", __FILE__, __LINE__);
	}

	df_array regions;
	df_array_init(&regions, sizeof(df_faces_named_region));
	DD_EXPECT_OK(t, df_faces_unpack_regions(df_interned_text(md.face_regions), df_item_metadata_dimensions(&md),
	                                        md.orientation, &regions));
	if (df_expect_size_eq(t, 1, regions.count, "one face region", __FILE__, __LINE__))
	{
		const df_faces_named_region* r0 = df_array_at(&regions, 0);
		expect_same_area(t, (df_rectd){0.7, 0.1, 0.1, 0.3}, r0->area,
		                 "turned upright as it is read, against the picture's shape and orientation", 1.0 / 16384.0,
		                 __FILE__, __LINE__);
	}

	df_array_free(&regions);
	df_file_scan_result_free(&scanned);
}

static void should_detect_the_face_in_a_portrait(dd_test* t)
{
	uint8_t sample_buf[DF_PATH_CAP];
	df_image* portrait = decode_picture(face_sample(df_cs("test.jpg"), dd_slice_of(sample_buf, sizeof sample_buf)),
	                                    false, (ld_size){0, 0});
	if (!df_expect_bool_eq(t, true, portrait != NULL, "libfacedetection's portrait decodes", __FILE__, __LINE__))
	{
		return;
	}

	mug_detector* detector = df_faces_make_detector();
	dd_arena scratch;
	df_faces_init_scratch(&scratch);
	df_faces_set found;
	df_faces_set_init(&found);

	DD_EXPECT_OK(t, df_faces_find(detector, &scratch, portrait, df_faces_defaults(), &found));
	df_expect_i32_eq(t, 240, found.extent.width, "faces are measured in the picture's own dimensions", __FILE__,
	                 __LINE__);
	df_expect_i32_eq(t, 320, found.extent.height, "faces are measured in the picture's own dimensions", __FILE__,
	                 __LINE__);
	if (df_expect_size_eq(t, 1, found.faces.count, "one face in a portrait", __FILE__, __LINE__))
	{
		const df_faces_face* face = df_array_at(&found.faces, 0);
		df_expect_bool_eq(t, true, face->confidence >= 85, "a clear face is found with confidence", __FILE__, __LINE__);

		/* The landmarks are a face's, in the detector's order: the eyes either side of the nose and above
		   it, the nose above the mouth. */
		const df_pointd left_eye = face->marks.points[0];
		const df_pointd right_eye = face->marks.points[1];
		const df_pointd nose = face->marks.points[2];
		const df_pointd left_mouth = face->marks.points[3];
		const df_pointd right_mouth = face->marks.points[4];
		df_expect_bool_eq(t, true, left_eye.x < nose.x && nose.x < right_eye.x, "the nose sits between the eyes",
		                  __FILE__, __LINE__);
		const double max_eye_y = left_eye.y > right_eye.y ? left_eye.y : right_eye.y;
		const double min_mouth_y = left_mouth.y < right_mouth.y ? left_mouth.y : right_mouth.y;
		df_expect_bool_eq(t, true, max_eye_y < nose.y, "the eyes are above the nose", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, nose.y < min_mouth_y, "the nose is above the mouth", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, left_mouth.x < right_mouth.x, "the mouth corners are in order", __FILE__, __LINE__);
		bool all_inside = true;
		for (int32_t m = 0; m < DF_FACES_LANDMARK_COUNT; ++m)
		{
			if (!rectd_contains(face->bounds, face->marks.points[m]))
			{
				all_inside = false;
			}
		}
		df_expect_bool_eq(t, true, all_inside, "the landmarks lie inside the box", __FILE__, __LINE__);

		/* Both floors decide what is reported. */
		df_faces_tuning sure = *df_faces_defaults();
		sure.detector_confidence = face->confidence + 1;
		df_faces_set filtered;
		df_faces_set_init(&filtered);
		(void)df_faces_find(detector, &scratch, portrait, &sure, &filtered);
		df_expect_size_eq(t, 0, filtered.faces.count, "a face below the confidence floor is not reported", __FILE__,
		                  __LINE__);

		df_faces_tuning large = *df_faces_defaults();
		large.min_face_edge_fraction = face->bounds.width / (double)found.extent.width + 0.05;
		df_faces_set_free(&filtered);
		df_faces_set_init(&filtered);
		(void)df_faces_find(detector, &scratch, portrait, &large, &filtered);
		df_expect_size_eq(t, 0, filtered.faces.count, "a face below the size floor is not reported", __FILE__,
		                  __LINE__);
		df_faces_set_free(&filtered);
	}

	df_faces_set_free(&found);
	dd_arena_free(&scratch);
	df_faces_destroy_detector(detector);
	df_image_release(portrait);
}

/* Most formats decode in the file's own orientation, so a portrait photograph reaches the detector on
   its side. The faces it reports are those of the picture as it is shown, whichever way it was stored. */
static void should_detect_faces_whatever_the_pictures_orientation(dd_test* t)
{
	uint8_t sample_buf[DF_PATH_CAP];
	df_image* upright = decode_picture(face_sample(df_cs("test.jpg"), dd_slice_of(sample_buf, sizeof sample_buf)),
	                                   false, (ld_size){0, 0});
	if (!df_expect_bool_eq(t, true, upright != NULL, "libfacedetection's portrait decodes", __FILE__, __LINE__))
	{
		return;
	}

	mug_detector* detector = df_faces_make_detector();
	dd_arena scratch;
	df_faces_init_scratch(&scratch);
	df_faces_set expected;
	df_faces_set_init(&expected);
	DD_EXPECT_OK(t, df_faces_find(detector, &scratch, upright, df_faces_defaults(), &expected));
	df_expect_size_eq(t, 1, expected.faces.count, "the upright portrait's face", __FILE__, __LINE__);

	for (int32_t o = (int32_t)DD_ORIENTATION_TOP_RIGHT; o <= (int32_t)DD_ORIENTATION_LEFT_BOTTOM; ++o)
	{
		const dd_orientation orientation = (dd_orientation)o;
		/* Stored so that the application's own turn shows the upright photograph. */
		df_image* stored = transform_image(upright, transform_inv_of_orientation(orientation), orientation);
		if (!df_expect_bool_eq(t, true, stored != NULL, "the photograph is stored turned", __FILE__, __LINE__))
		{
			continue;
		}
		df_expect_bool_eq(t, dd_orientation_swaps_axes(orientation), stored->pixels.width == upright->pixels.height,
		                  "a quarter turn is stored on its side", __FILE__, __LINE__);

		df_faces_set found;
		df_faces_set_init(&found);
		DD_EXPECT_OK(t, df_faces_find(detector, &scratch, stored, df_faces_defaults(), &found));
		df_expect_i32_eq(t, upright->pixels.width, found.extent.width, "faces are measured upright", __FILE__,
		                 __LINE__);
		df_expect_i32_eq(t, upright->pixels.height, found.extent.height, "faces are measured upright", __FILE__,
		                 __LINE__);

		/* Nothing is resampled at this size, so the network reads the same plane and answers the same. */
		expect_same_faces(t, &expected, &found, 1e-3, "the faces of the picture as it is shown", __FILE__, __LINE__);
		df_faces_set_free(&found);
		df_image_release(stored);
	}

	df_faces_set_free(&expected);
	dd_arena_free(&scratch);
	df_faces_destroy_detector(detector);
	df_image_release(upright);
}

static void should_detect_faces_alike_in_planar_and_packed_decodes(dd_test* t)
{
	uint8_t sample_buf[DF_PATH_CAP];
	const dd_string path = face_sample(df_cs("test2.jpg"), dd_slice_of(sample_buf, sizeof sample_buf));
	df_image* packed = decode_picture(path, false, (ld_size){0, 0});
	df_image* planar = decode_picture(path, true, (ld_size){0, 0});
	if (!df_expect_bool_eq(t, true, packed != NULL && draw_pixel_is_packed(packed->pixels.format),
	                       "the sample decodes packed", __FILE__, __LINE__) ||
	    !df_expect_bool_eq(t, true, planar != NULL && planar->pixels.format == DD_PIXEL_NV12,
	                       "the sample decodes planar", __FILE__, __LINE__))
	{
		df_image_release(packed);
		df_image_release(planar);
		return;
	}

	mug_detector* detector = df_faces_make_detector();
	dd_arena scratch;
	df_faces_init_scratch(&scratch);
	df_faces_set from_packed;
	df_faces_set from_planar;
	df_faces_set_init(&from_packed);
	df_faces_set_init(&from_planar);

	DD_EXPECT_OK(t, df_faces_find(detector, &scratch, packed, df_faces_defaults(), &from_packed));
	DD_EXPECT_OK(t, df_faces_find(detector, &scratch, planar, df_faces_defaults(), &from_planar));

	/* The planar decode's luminance comes straight from its Y plane and the packed one's from colour
	   converted back, so they differ by rounding and no more. */
	expect_same_faces(t, &from_packed, &from_planar, 0.5, "one picture, decoded either way", __FILE__, __LINE__);

	df_faces_set_free(&from_packed);
	df_faces_set_free(&from_planar);
	dd_arena_free(&scratch);
	df_faces_destroy_detector(detector);
	df_image_release(packed);
	df_image_release(planar);
}

static void should_detect_faces_in_a_picture_larger_than_the_detector_reads(dd_test* t)
{
	uint8_t sample_buf[DF_PATH_CAP];
	df_image* group = decode_picture(face_sample(df_cs("test2.jpg"), dd_slice_of(sample_buf, sizeof sample_buf)), false,
	                                 (ld_size){0, 0});
	if (!df_expect_bool_eq(t, true, group != NULL, "libfacedetection's group photograph decodes", __FILE__, __LINE__))
	{
		return;
	}

	mug_detector* detector = df_faces_make_detector();
	dd_arena scratch;
	df_faces_init_scratch(&scratch);
	df_faces_set full;
	df_faces_set_init(&full);
	DD_EXPECT_OK(t, df_faces_find(detector, &scratch, group, df_faces_defaults(), &full));

	/* The detector reads a plane whose long edge is 320 here, so every box it finds is scaled back to
	   the picture's own dimensions. */
	df_faces_tuning bounded = *df_faces_defaults();
	bounded.detector_edge = 320;
	df_faces_set reduced;
	df_faces_set_init(&reduced);
	DD_EXPECT_OK(t, df_faces_find(detector, &scratch, group, &bounded, &reduced));
	df_expect_i32_eq(t, group->pixels.width, reduced.extent.width, "faces are measured in the picture's dimensions",
	                 __FILE__, __LINE__);
	df_expect_size_eq(t, full.faces.count, reduced.faces.count, "a reduced picture still shows these faces", __FILE__,
	                  __LINE__);

	for (size_t i = 0; i < reduced.faces.count; ++i)
	{
		const df_faces_face* face = df_array_at(&reduced.faces, i);
		bool matched = false;
		for (size_t j = 0; j < full.faces.count; ++j)
		{
			const df_faces_face* f = df_array_at(&full.faces, j);
			if (box_overlap(face->bounds, f->bounds) >= 0.6)
			{
				matched = true;
				break;
			}
		}
		df_expect_bool_eq(t, true, matched, "each face is where the full picture has it", __FILE__, __LINE__);
	}

	/* Reduced while still on its side and turned after, a stored quarter turn reads as nearly the same
	   plane as the upright picture. */
	df_image* stored = transform_image(group, transform_inv_of_orientation(DD_ORIENTATION_RIGHT_TOP),
	                                   DD_ORIENTATION_RIGHT_TOP);
	if (df_expect_bool_eq(t, true, stored != NULL, "the photograph is stored turned", __FILE__, __LINE__))
	{
		df_faces_set turned;
		df_faces_set_init(&turned);
		DD_EXPECT_OK(t, df_faces_find(detector, &scratch, stored, &bounded, &turned));
		expect_same_faces(t, &reduced, &turned, 1.5, "a reduced picture stored on its side", __FILE__, __LINE__);
		df_faces_set_free(&turned);
		df_image_release(stored);
	}

	df_faces_set_free(&reduced);
	df_faces_set_free(&full);
	dd_arena_free(&scratch);
	df_faces_destroy_detector(detector);
	df_image_release(group);
}

static void should_detect_no_face_where_there_is_none(dd_test* t)
{
	mug_detector* detector = df_faces_make_detector();
	mug_embedder* embedder = df_faces_make_embedder();
	dd_arena scratch;
	df_faces_init_scratch(&scratch);

	uint8_t files_buf[DF_PATH_CAP];
	const dd_string files_folder = df_test_files_folder(dd_slice_of(files_buf, sizeof files_buf));
	const char* const names[] = {"IMG_9340.JPG", "IMG_0096.JPG"};
	const int32_t edge = df_faces_defaults()->decode_edge;

	/* A city's windows and a dog looking at the camera must not acquire faces on a closer look. */
	for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i)
	{
		uint8_t path_buf[DF_PATH_CAP];
		const dd_string path = combine_path(files_folder, df_cs(names[i]), dd_slice_of(path_buf, sizeof path_buf));
		df_image* picture = decode_picture(path, false, (ld_size){edge, edge});
		if (df_expect_bool_eq(t, true, picture != NULL, "the fixture decodes", __FILE__, __LINE__))
		{
			df_faces_record rec;
			df_faces_record_init(&rec);
			const df_faces_named_region_view no_reg = {NULL, 0};
			(void)df_faces_read_record(detector, embedder, &scratch, picture, no_reg, df_faces_defaults(), &rec);
			df_expect_size_eq(t, 0, rec.faces.count, "nobody is in the picture", __FILE__, __LINE__);
			df_faces_record_free(&rec);
			df_image_release(picture);
		}
	}

	df_image* ten_bit = df_image_create(DD_PIXEL_P010, 64, 64);
	df_expect_bool_eq(t, true, ten_bit != NULL, "P010 surface", __FILE__, __LINE__);
	df_faces_set found;
	df_faces_set_init(&found);
	if (ten_bit != NULL)
	{
		(void)df_faces_find(detector, &scratch, ten_bit, df_faces_defaults(), &found);
		df_expect_size_eq(t, 0, found.faces.count, "a format the detector does not read finds no face", __FILE__,
		                  __LINE__);
		df_image_release(ten_bit);
	}
	df_faces_set_free(&found);
	df_faces_set_init(&found);
	(void)df_faces_find(detector, &scratch, NULL, df_faces_defaults(), &found);
	df_expect_size_eq(t, 0, found.faces.count, "no picture, no face", __FILE__, __LINE__);
	df_faces_set_free(&found);

	dd_arena_free(&scratch);
	df_faces_destroy_embedder(embedder);
	df_faces_destroy_detector(detector);
}

static uint8_t wave_byte(int32_t t)
{
	const int32_t m = t % 510 - 255;
	return (uint8_t)(m < 0 ? -m : m);
}

/* A picture whose colour changes everywhere, so a crop sampled from the wrong pixels would show: three waves of
   whole numbers. */
static df_image* wave_picture(bool turned)
{
	/* Turned, the picture is stored on its side - its first row is its right-hand side - as a phone holding it
	   upright stores it, and says so by its orientation. */
	const ld_size shown = {400, 300};
	const ld_size stored = turned ? (ld_size){shown.height, shown.width} : shown;
	df_image* result = df_image_create(DD_PIXEL_BGRA8, stored.width, stored.height);
	if (result == NULL)
	{
		return NULL;
	}
	result->orientation = turned ? DD_ORIENTATION_RIGHT_TOP : DD_ORIENTATION_TOP_LEFT;

	for (int32_t y = 0; y < shown.height; ++y)
	{
		for (int32_t x = 0; x < shown.width; ++x)
		{
			const int32_t sx = turned ? y : x;
			const int32_t sy = turned ? shown.width - 1 - x : y;
			uint8_t* const p = result->pixels.pixels + (ptrdiff_t)sy * result->pixels.stride + (size_t)sx * 4u;
			p[0] = wave_byte(x * 5 + y * 3);
			p[1] = wave_byte(x * 2 + y * 7);
			p[2] = wave_byte(x * 3 + y + 100);
			p[3] = 255;
		}
	}
	return result;
}

static const df_faces_landmarks WAVE_FACE = {{
	{151.25, 121.5},
	{229.75, 117.25},
	{192.5, 161.75},
	{158.0, 201.5},
	{223.5, 197.0},
}};

/* The picture's face, embedded as the scan embeds one, from its upright landmarks. */
static bool embed_wave_face(const mug_embedder* embedder, dd_arena* scratch, bool turned, df_faces_vector* out)
{
	df_image* picture = wave_picture(turned);
	if (picture == NULL)
	{
		return false;
	}
	const bool ok = df_faces_embed(embedder, scratch, picture, WAVE_FACE, out, df_faces_defaults());
	df_image_release(picture);
	return ok;
}

static void should_embed_a_face_alike_whatever_the_decodes_orientation(dd_test* t)
{
	mug_embedder* embedder = df_faces_make_embedder();
	if (!df_expect_bool_eq(t, true, embedder != NULL, "the network loads", __FILE__, __LINE__))
	{
		return;
	}

	dd_arena scratch;
	df_faces_init_scratch(&scratch);

	/* A quarter turn moves every pixel centre onto another, so the crop - and the vector - are the same. */
	df_faces_vector upright;
	df_faces_vector turned;
	const bool ok_u = embed_wave_face(embedder, &scratch, false, &upright);
	const bool ok_t = embed_wave_face(embedder, &scratch, true, &turned);
	if (df_expect_bool_eq(t, true, ok_u && ok_t, "both embed", __FILE__, __LINE__))
	{
		df_expect_bool_eq(t, true, df_faces_similarity_vector(&upright, &turned) > 0.99999f,
		                  "a stored turn changes nothing", __FILE__, __LINE__);
	}

	dd_arena_free(&scratch);
	df_faces_destroy_embedder(embedder);
}

/* docs/faces.md#43-embedding: the networks are held while a detector or an embedder uses them, and loaded again for the
   next, with the model id every stored record carries unchanged. */
static void should_hold_the_face_networks_only_while_they_are_used(dd_test* t)
{
	const uint64_t before = df_memory_usage_now(DF_MEMORY_FACE_NETWORKS).live_bytes;
	const uint32_t model = df_faces_model_id();
	df_expect_u64_eq(t, before, df_memory_usage_now(DF_MEMORY_FACE_NETWORKS).live_bytes, "the model id holds nothing",
	                 __FILE__, __LINE__);

	dd_arena scratch;
	df_faces_init_scratch(&scratch);
	df_faces_vector vectors[2];
	bool embedded = true;
	for (size_t i = 0; i < 2; ++i)
	{
		mug_detector* detector = df_faces_make_detector();
		mug_embedder* embedder = df_faces_make_embedder();
		mug_embedder* other = df_faces_make_embedder();
		df_expect_bool_eq(t, true, detector != NULL && embedder != NULL && other != NULL, "the networks load", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, true, df_memory_usage_now(DF_MEMORY_FACE_NETWORKS).live_bytes > before, "and are held",
		                  __FILE__, __LINE__);

		df_faces_destroy_detector(detector);
		df_faces_destroy_embedder(other);
		embedded = embedded && embedder != NULL && embed_wave_face(embedder, &scratch, false, &vectors[i]);
		df_faces_destroy_embedder(embedder);
		df_expect_u64_eq(t, before, df_memory_usage_now(DF_MEMORY_FACE_NETWORKS).live_bytes, "the last use frees them",
		                 __FILE__, __LINE__);
	}
	dd_arena_free(&scratch);

	if (df_expect_bool_eq(t, true, embedded, "an embedder outlives the others", __FILE__, __LINE__))
	{
		df_expect_bool_eq(t, true, memcmp(&vectors[0], &vectors[1], sizeof vectors[0]) == 0,
		                  "a network loaded again embeds the same", __FILE__, __LINE__);
	}
	df_expect_u32_eq(t, model, df_faces_model_id(), "under the same model id", __FILE__, __LINE__);
}

/* ---- Tests 11..25 -------------------------------------------------------------------------------------------- */

static df_faces_vector make_random_unit_vector(test_rng* rng)
{
	df_faces_vector v;
	float length = 0.0f;
	for (size_t k = 0; k < DF_FACES_VECTOR_SIZE; ++k)
	{
		v.v[k] = test_rng_normal(rng, 1.0f);
		length += v.v[k] * v.v[k];
	}
	const float inv = 1.0f / sqrtf(length);
	for (size_t k = 0; k < DF_FACES_VECTOR_SIZE; ++k)
	{
		v.v[k] *= inv;
	}
	return v;
}

static void should_quantize_face_hashes_closely(dd_test* t)
{
	/* Vectors of the kind SFace makes: normalised, their values spread around zero. */
	test_rng rng = {7u};
	float worst = 0.0f;
	float total = 0.0f;
	const int32_t pairs = 200;

	for (int32_t i = 0; i < pairs; ++i)
	{
		const df_faces_vector a = make_random_unit_vector(&rng);
		df_faces_vector b = make_random_unit_vector(&rng);
		/* Half the pairs resemble each other, as faces of one person do. */
		if (i % 2 == 0)
		{
			float length = 0.0f;
			for (size_t k = 0; k < DF_FACES_VECTOR_SIZE; ++k)
			{
				b.v[k] = a.v[k] + b.v[k] * 0.8f;
				length += b.v[k] * b.v[k];
			}
			const float inv = 1.0f / sqrtf(length);
			for (size_t k = 0; k < DF_FACES_VECTOR_SIZE; ++k)
			{
				b.v[k] *= inv;
			}
		}

		const df_faces_hash qa = df_faces_quantize(&a);
		const df_faces_hash qb = df_faces_quantize(&b);
		const float error = fabsf(df_faces_similarity_vector(&a, &b) - df_faces_similarity_hash(&qa, &qb));
		if (error > worst)
		{
			worst = error;
		}
		total += error;
	}

	/* docs/faces.md#51-the-face-record: typically less than a thousandth. */
	df_expect_bool_eq(t, true, total / (float)pairs < 0.001f, "a face hash keeps its similarities", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, worst < 0.005f, "even at its worst", __FILE__, __LINE__);
	df_faces_vector zero_vec;
	memset(&zero_vec, 0, sizeof zero_vec);
	const df_faces_hash zero_hash = df_faces_quantize(&zero_vec);
	df_expect_bool_eq(t, true, df_faces_hash_is_empty(&zero_hash), "nothing quantizes to nothing", __FILE__, __LINE__);

	/* The dot product written for the processor is the plain one, to the last unit, at the extremes too. */
	for (int32_t i = 0; i < 50; ++i)
	{
		int8_t a[DF_FACES_VECTOR_SIZE];
		int8_t b[DF_FACES_VECTOR_SIZE];
		for (size_t k = 0; k < DF_FACES_VECTOR_SIZE; ++k)
		{
			const int32_t ra = (int32_t)(test_rng_u32(&rng) % 255u) - 127;
			const int32_t rb = (int32_t)(test_rng_u32(&rng) % 255u) - 127;
			a[k] = (int8_t)(i == 0 ? 127 : (i == 1 ? -127 : ra));
			b[k] = (int8_t)(i == 0 ? -127 : (i == 1 ? -127 : rb));
		}
		int32_t plain = 0;
		for (size_t k = 0; k < DF_FACES_VECTOR_SIZE; ++k)
		{
			plain += (int32_t)a[k] * (int32_t)b[k];
		}
		df_expect_i32_eq(t, plain, df_faces_dot_values(a, b), "the dot product", __FILE__, __LINE__);
	}
}

static void should_measure_how_square_on_a_face_is(dd_test* t)
{
	const df_faces_landmarks square_on = {{{100, 100}, {160, 100}, {130, 130}, {110, 160}, {150, 160}}};
	const df_faces_quality q = df_faces_measure_quality(square_on);
	df_expect_near(t, 60.0, q.eye_distance, 1e-9, "the eyes' distance", __FILE__, __LINE__);
	df_expect_near(t, 1.0, q.frontal, 1e-9, "a nose between level eyes is square-on", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_faces_is_good(q, 95, df_faces_defaults()), "a large square-on face is good", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, false, df_faces_is_good(q, 70, df_faces_defaults()), "unless the detector doubts it", __FILE__,
	                  __LINE__);

	const df_faces_landmarks turned = {{{100, 100}, {160, 100}, {158, 130}, {110, 160}, {150, 160}}};
	df_expect_bool_eq(t, true, df_faces_measure_quality(turned).frontal < 0.2,
	                  "a nose over one eye is a face turned away", __FILE__, __LINE__);

	const df_faces_landmarks small_face = {{{100, 100}, {110, 100}, {105, 105}, {102, 110}, {108, 110}}};
	df_expect_bool_eq(t, false, df_faces_is_good(df_faces_measure_quality(small_face), 95, df_faces_defaults()),
	                  "a small face carries too little", __FILE__, __LINE__);
}

/* A face near the picture's edge, or larger than its shorter side allows a margin for, is cut from inside the picture
   - the square moved in, or made no wider than that side - rather than beside a smear of its edge pixels. */
static void should_keep_a_face_tile_inside_its_picture(dd_test* t)
{
	/* Each pixel's red is its column and its green its row, so a tile shows where in the picture it was cut from. */
	df_image* picture = df_image_create(DD_PIXEL_BGRX8, 200, 100);
	if (!df_expect_bool_eq(t, true, picture != NULL, "picture allocated", __FILE__, __LINE__))
	{
		return;
	}
	for (int32_t y = 0; y < 100; ++y)
	{
		uint8_t* line = picture->pixels.pixels + (ptrdiff_t)y * picture->pixels.stride;
		for (int32_t x = 0; x < 200; ++x)
		{
			line[x * 4] = (uint8_t)x;
			line[x * 4 + 1] = (uint8_t)y;
			line[x * 4 + 2] = 0;
			line[x * 4 + 3] = 255;
		}
	}

	df_image* at_edge = df_faces_cut_tile(picture, (df_rectd){0.0, 0.3, 0.15, 0.3}, 48);
	if (df_expect_bool_eq(t, true, at_edge != NULL, "a face at the left edge is cut", __FILE__, __LINE__))
	{
		const uint8_t* row = at_edge->pixels.pixels + 24u * at_edge->pixels.stride;
		df_expect_bool_eq(t, true, row[0] == 0 && row[4] > row[0] && row[40] > row[36],
		                  "from the picture's own columns, from its edge in", __FILE__, __LINE__);
		df_image_release(at_edge);
	}

	df_image* tall = df_faces_cut_tile(picture, (df_rectd){0.4, 0.0, 0.4, 1.0}, 50);
	if (df_expect_bool_eq(t, true, tall != NULL, "a face as tall as the picture is cut", __FILE__, __LINE__))
	{
		const uint8_t* r0 = tall->pixels.pixels;
		const uint8_t* r1 = tall->pixels.pixels + tall->pixels.stride;
		df_expect_bool_eq(t, true, r0[1] <= 1 && r1[1] > r0[1],
		                  "no wider than the picture's height, from its top row down", __FILE__, __LINE__);
		df_image_release(tall);
	}

	df_image_release(picture);
}

static void should_pack_a_face_record_as_the_index_keeps_it(dd_test* t)
{
	df_faces_record record;
	df_faces_record_init(&record);
	record.model = df_faces_model_id();
	const txt_day day = {.year = 2024, .month = 5, .day = 6, .hour = 7, .minute = 8, .second = 9};
	record.stamp = (int64_t)txt_date_from_day(day).intervals;
	record.extent = (ld_size){1600, 1200};

	const df_faces_vector v1 = axis_vector(3, 0.05f, 1);
	const df_faces_vector v2 = axis_vector(9, 0.05f, 2);
	df_faces_found_face* f0 = df_array_push(&record.faces);
	*f0 = face_like(&v1, (df_rectd){0.25, 0.5, 0.125, 0.25}, true);
	f0->marks.points[2] = (df_pointd){0.3, 0.6};
	dd_string* d0 = df_array_push(&f0->dismissed);
	*d0 = df_intern(df_cs("Jane Doe"));
	dd_string* d1 = df_array_push(&f0->dismissed);
	*d1 = df_intern(df_cs("Ann"));

	df_faces_found_face* f1 = df_array_push(&record.faces);
	*f1 = face_like(&v2, (df_rectd){-0.1, 0.9, 0.3, 0.3}, false);
	f1->flags |= (uint8_t)DF_FACES_FLAG_HIDDEN;

	df_array packed;
	df_array_init(&packed, sizeof(uint8_t));
	DD_EXPECT_OK(t, df_faces_pack_record(&record, &packed));
	df_expect_bool_eq(t, true, packed.count < 24u + 2u * 170u + 40u, "about 170 bytes a face", __FILE__, __LINE__);

	df_faces_record unpacked;
	df_faces_record_init(&unpacked);
	const dd_status unpack_st = df_faces_unpack_record(df_array_bytes(&packed), &unpacked);
	if (df_expect_bool_eq(t, true, unpack_st == DD_OK, "the record reads back", __FILE__, __LINE__))
	{
		df_expect_u32_eq(t, record.model, unpacked.model, "its model", __FILE__, __LINE__);
		df_expect_u32_eq(t, record.detection_revision, unpacked.detection_revision, "its detection revision", __FILE__,
		                 __LINE__);
		df_expect_date_eq(t, record.stamp, unpacked.stamp, "its stamp", __FILE__, __LINE__);
		df_expect_i32_eq(t, 1600, unpacked.extent.width, "its extent", __FILE__, __LINE__);
		if (df_expect_size_eq(t, 2, unpacked.faces.count, "its faces", __FILE__, __LINE__))
		{
			const df_faces_found_face* u0 = df_array_at(&unpacked.faces, 0);
			const df_faces_found_face* u1 = df_array_at(&unpacked.faces, 1);
			expect_same_area(t, f1->box, u1->box, "a box past the edge, to 16 bits", 1e-4, __FILE__, __LINE__);
			df_expect_near(t, 0.3, u0->marks.points[2].x, 1e-4, "a landmark", __FILE__, __LINE__);
			df_expect_bool_eq(t, true, df_faces_hash_eq(&f0->hash, &u0->hash), "the face hash exactly", __FILE__,
			                  __LINE__);
			df_expect_bool_eq(t, true, df_faces_found_face_is_hidden(u1) && !df_faces_found_face_is_good(u1),
			                  "the flags", __FILE__, __LINE__);
			df_expect_size_eq(t, 2, u0->dismissed.count, "the dismissals", __FILE__, __LINE__);
			if (u0->dismissed.count >= 1)
			{
				const dd_string* dm0 = df_array_at(&u0->dismissed, 0);
				df_expect_text_ieq(t, df_cs("Jane Doe"), *dm0, "a dismissed name", __FILE__, __LINE__);
			}
		}
	}

	/* Goodness is judged as a record is read, from the measures it keeps, so floors corrected in a later release need
	   no picture read again: a flag set by an earlier judgment does not stand against them. */
	df_faces_record judged;
	df_faces_record_init(&judged);
	DD_EXPECT_OK(t, df_faces_record_copy(&judged, &record));
	((df_faces_found_face*)df_array_at(&judged.faces, 0))->flags &= (uint8_t)~DF_FACES_FLAG_GOOD;
	((df_faces_found_face*)df_array_at(&judged.faces, 1))->flags |= (uint8_t)DF_FACES_FLAG_GOOD;
	df_array judged_packed;
	df_array_init(&judged_packed, sizeof(uint8_t));
	DD_EXPECT_OK(t, df_faces_pack_record(&judged, &judged_packed));
	df_faces_record rejudged;
	df_faces_record_init(&rejudged);
	const bool rejudged_ok = df_faces_unpack_record(df_array_bytes(&judged_packed), &rejudged) == DD_OK &&
	                         rejudged.faces.count == 2 &&
	                         df_faces_found_face_is_good(df_array_at(&rejudged.faces, 0)) &&
	                         !df_faces_found_face_is_good(df_array_at(&rejudged.faces, 1));
	df_expect_bool_eq(t, true, rejudged_ok, "a face is good by its measures, whatever flag it was kept with", __FILE__,
	                  __LINE__);
	df_faces_record_free(&rejudged);
	df_array_free(&judged_packed);
	df_faces_record_free(&judged);

	/* A later release's record: a longer header and a longer face, which this build steps over. */
	const size_t header = 24;
	const size_t stride = packed.p[2];
	df_array later;
	df_array_init(&later, sizeof(uint8_t));
	df_array_append(&later, dd_view_u8_make(packed.p, header));
	later.p[1] = (uint8_t)(header + 4);
	later.p[2] = (uint8_t)(stride + 2);
	for (int32_t k = 0; k < 4; ++k)
	{
		*(uint8_t*)df_array_push(&later) = 0xEE;
	}
	for (size_t i = 0; i < 2; ++i)
	{
		df_array_append(&later, dd_view_u8_make(packed.p + header + i * stride, stride));
		*(uint8_t*)df_array_push(&later) = 0xEE;
		*(uint8_t*)df_array_push(&later) = 0xEE;
	}
	df_array_append(&later, dd_view_u8_make(packed.p + header + 2 * stride, packed.count - (header + 2 * stride)));

	df_faces_record stepped;
	df_faces_record_init(&stepped);
	const dd_status stepped_st = df_faces_unpack_record(df_array_bytes(&later), &stepped);
	df_expect_bool_eq(t, true, stepped_st == DD_OK, "a later record reads", __FILE__, __LINE__);
	if (stepped_st == DD_OK && stepped.faces.count == 2)
	{
		const df_faces_found_face* s0 = df_array_at(&stepped.faces, 0);
		const df_faces_found_face* s1 = df_array_at(&stepped.faces, 1);
		df_expect_bool_eq(t, true, df_faces_hash_eq(&f1->hash, &s1->hash), "its fields stepped over", __FILE__,
		                  __LINE__);
		df_expect_size_eq(t, 2, s0->dismissed.count, "and its dismissals still found", __FILE__, __LINE__);
	}
	df_faces_record_free(&stepped);
	df_array_free(&later);

	/* docs/faces.md#33-videos: a video's record says so, and keeps each face's frame and where its person was seen. */
	df_faces_record video;
	df_faces_record_init(&video);
	DD_EXPECT_OK(t, df_faces_record_copy(&video, &record));
	video.video = true;
	df_faces_found_face* vf0 = df_array_at(&video.faces, 0);
	vf0->time_ms = 61250;
	*(df_faces_time_span*)df_array_push(&vf0->seen) = (df_faces_time_span){0, 4500};
	*(df_faces_time_span*)df_array_push(&vf0->seen) = (df_faces_time_span){58000, 70125};
	df_faces_found_face* vf1 = df_array_at(&video.faces, 1);
	vf1->time_ms = 3000;
	*(df_faces_time_span*)df_array_push(&vf1->seen) = (df_faces_time_span){2500, 3500};

	df_array video_packed;
	df_array_init(&video_packed, sizeof(uint8_t));
	DD_EXPECT_OK(t, df_faces_pack_record(&video, &video_packed));
	df_faces_record video_read;
	df_faces_record_init(&video_read);
	const dd_status vr_st = df_faces_unpack_record(df_array_bytes(&video_packed), &video_read);

	df_faces_record expected;
	df_faces_record_init(&expected);
	DD_EXPECT_OK(t, df_faces_record_copy(&expected, &unpacked));
	expected.video = true;
	for (size_t i = 0; i < expected.faces.count; ++i)
	{
		df_faces_found_face* ef = df_array_at(&expected.faces, i);
		const df_faces_found_face* vf = df_array_at(&video.faces, i);
		ef->time_ms = vf->time_ms;
		df_array_copy(&ef->seen, &vf->seen);
	}
	df_expect_bool_eq(t, true, vr_st == DD_OK && df_faces_record_eq(&video_read, &expected),
	                  "a video's record reads back whole", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, unpacked.video, "and a picture's is not a video's", __FILE__, __LINE__);

	df_faces_record cut_video;
	df_faces_record_init(&cut_video);
	const dd_view_u8 cut_view = dd_view_u8_make(video_packed.p, video_packed.count - 3);
	df_expect_bool_eq(t, false, df_faces_unpack_record(cut_view, &cut_video) == DD_OK,
	                  "a cut list of where faces were seen reads as none", __FILE__, __LINE__);
	df_faces_record_free(&cut_video);
	df_faces_record_free(&expected);
	df_faces_record_free(&video_read);
	df_array_free(&video_packed);
	df_faces_record_free(&video);

	/* One written before faces kept a time - a shorter face, and no flags - reads as a picture's, at no time. */
	const size_t earlier_stride = 166;
	df_array earlier;
	df_array_init(&earlier, sizeof(uint8_t));
	df_array_append(&earlier, dd_view_u8_make(packed.p, header));
	earlier.p[2] = (uint8_t)earlier_stride;
	earlier.p[22] = 0;
	earlier.p[23] = 0;
	for (size_t i = 0; i < 2; ++i)
	{
		df_array_append(&earlier, dd_view_u8_make(packed.p + header + i * stride, earlier_stride));
	}
	df_array_append(&earlier, dd_view_u8_make(packed.p + header + 2 * stride, packed.count - (header + 2 * stride)));
	df_faces_record read_earlier;
	df_faces_record_init(&read_earlier);
	const dd_status re_st = df_faces_unpack_record(df_array_bytes(&earlier), &read_earlier);
	df_expect_bool_eq(t, true, re_st == DD_OK && df_faces_record_eq(&read_earlier, &unpacked),
	                  "a record from before faces kept a time reads as it did", __FILE__, __LINE__);
	df_faces_record_free(&read_earlier);
	df_array_free(&earlier);

	df_array old;
	df_array_init(&old, sizeof(uint8_t));
	df_array_copy(&old, &packed);
	old.p[21] = 0; /* The formerly reserved detection byte. */
	df_faces_record before_retry;
	df_faces_record_init(&before_retry);
	const dd_status br_st = df_faces_unpack_record(df_array_bytes(&old), &before_retry);
	df_expect_bool_eq(t, true,
	                  br_st == DD_OK && before_retry.detection_revision < DF_FACES_DETECTION_REVISION &&
	                      before_retry.faces.count >= 1 &&
	                      df_faces_hash_eq(&((const df_faces_found_face*)df_array_at(&before_retry.faces, 0))->hash,
	                                       &f0->hash),
	                  "an older scan can be revisited without invalidating its signatures", __FILE__, __LINE__);
	df_faces_record_free(&before_retry);
	df_array_free(&old);

	df_faces_record dummy;
	df_faces_record_init(&dummy);
	df_expect_bool_eq(t, false, df_faces_unpack_record(dd_view_u8_make(packed.p, 30), &dummy) == DD_OK,
	                  "a cut record reads as none", __FILE__, __LINE__);

	df_array future;
	df_array_init(&future, sizeof(uint8_t));
	df_array_copy(&future, &packed);
	future.p[0] = 9;
	df_expect_bool_eq(t, false, df_faces_unpack_record(df_array_bytes(&future), &dummy) == DD_OK,
	                  "nor does a format this build does not read", __FILE__, __LINE__);
	df_array_free(&future);
	df_faces_record_free(&dummy);

	df_faces_record_free(&unpacked);
	df_array_free(&packed);
	df_faces_record_free(&record);
}

/* A correction to how faces are found has the pictures read again, and the marks the user put on their faces carry to
   the faces found again in the same places, rather than going with the record they were kept in. */
static void should_keep_the_marks_on_faces_found_again(dd_test* t)
{
	df_faces_record before;
	df_faces_record_init(&before);
	const df_faces_vector b0v = axis_vector(3, 0.05f, 1);
	const df_faces_vector b1v = axis_vector(9, 0.05f, 2);
	df_faces_found_face* bf0 = df_array_push(&before.faces);
	*bf0 = face_like(&b0v, (df_rectd){0.1, 0.1, 0.2, 0.2}, true);
	bf0->flags |= (uint8_t)DF_FACES_FLAG_HIDDEN;
	df_faces_found_face* bf1 = df_array_push(&before.faces);
	*bf1 = face_like(&b1v, (df_rectd){0.6, 0.5, 0.2, 0.2}, true);
	*(dd_string*)df_array_push(&bf1->dismissed) = df_intern(df_cs("Jane Doe"));

	/* Found again a little apart, in another order, beside a face the earlier reading missed. */
	df_faces_record after;
	df_faces_record_init(&after);
	const df_faces_vector a0v = axis_vector(9, 0.05f, 3);
	const df_faces_vector a1v = axis_vector(5, 0.05f, 4);
	const df_faces_vector a2v = axis_vector(3, 0.05f, 5);
	df_faces_found_face* af0 = df_array_push(&after.faces);
	*af0 = face_like(&a0v, (df_rectd){0.61, 0.51, 0.19, 0.2}, true);
	*(dd_string*)df_array_push(&af0->dismissed) = df_intern(df_cs("jane doe"));
	*(df_faces_found_face*)df_array_push(&after.faces) = face_like(&a1v, (df_rectd){0.35, 0.7, 0.1, 0.1}, true);
	*(df_faces_found_face*)df_array_push(&after.faces) = face_like(&a2v, (df_rectd){0.11, 0.09, 0.2, 0.21}, true);

	DD_EXPECT_OK(t, df_faces_carry_marks(&before, &after));
	const df_faces_found_face* r0 = df_array_at(&after.faces, 0);
	const df_faces_found_face* r1 = df_array_at(&after.faces, 1);
	const df_faces_found_face* r2 = df_array_at(&after.faces, 2);
	df_expect_bool_eq(t, true, df_faces_found_face_is_hidden(r2), "a hidden face stays hidden", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_faces_found_face_is_hidden(r0) || df_faces_found_face_is_hidden(r1),
	                  "and no other is hidden", __FILE__, __LINE__);
	df_expect_size_eq(t, 1, r0->dismissed.count, "a dismissal carried once, whatever its case", __FILE__, __LINE__);
	df_expect_size_eq(t, 0, r1->dismissed.count, "and a face found for the first time has no marks", __FILE__,
	                  __LINE__);

	df_faces_record_free(&after);
	df_faces_record_free(&before);
}

typedef struct video_slice_ctx
{
	const df_array* keys; /* double */
	df_array* read;       /* double */
} video_slice_ctx;

static bool video_slice_reader(void* ctx, double from, double* out_time)
{
	video_slice_ctx* c = (video_slice_ctx*)ctx;
	for (size_t i = 0; i < c->keys->count; ++i)
	{
		const double k = *(const double*)df_array_at(c->keys, i);
		if (k >= from - 0.001)
		{
			*(double*)df_array_push(c->read) = k;
			*out_time = k;
			return true;
		}
	}
	return false;
}

static bool video_repeat_reader(void* ctx, double from, double* out_time)
{
	(void)from;
	int32_t* calls = (int32_t*)ctx;
	*calls += 1;
	*out_time = 0.0;
	return true;
}

static void fill_every_key(df_array* keys, double length, double gap)
{
	df_array_clear(keys);
	for (int32_t i = 0; (double)i * gap < length; ++i)
	{
		*(double*)df_array_push(keys) = (double)i * gap;
	}
}

/* docs/faces.md#33-videos: a video is read at the first key frame of each of 256 parts of its length - a short clip at
   every key frame, a long one at no more than 256 - whatever its key frames are. */
static void should_read_a_video_at_the_first_key_frame_of_each_part(dd_test* t)
{
	df_array keys;
	df_array read;
	df_array_init(&keys, sizeof(double));
	df_array_init(&read, sizeof(double));
	video_slice_ctx ctx = {&keys, &read};

	fill_every_key(&keys, 60.0, 1.0);
	df_array_clear(&read);
	(void)df_faces_read_video_slices(60.0, video_slice_reader, &ctx, DF_FACES_VIDEO_SLICES);
	bool phone_eq = read.count == keys.count;
	for (size_t i = 0; i < read.count && phone_eq; ++i)
	{
		phone_eq = *(const double*)df_array_at(&read, i) == *(const double*)df_array_at(&keys, i);
	}
	df_expect_bool_eq(t, true, phone_eq, "a phone's clip, a key frame a second, is read at every one", __FILE__,
	                  __LINE__);

	fill_every_key(&keys, 120.0, 1.0 / 30.0);
	df_array_clear(&read);
	(void)df_faces_read_video_slices(120.0, video_slice_reader, &ctx, DF_FACES_VIDEO_SLICES);
	df_expect_size_eq(t, DF_FACES_VIDEO_SLICES, read.count, "a clip all of key frames is read 256 times", __FILE__,
	                  __LINE__);
	bool even = read.count >= 2 && *(const double*)df_array_at(&read, 0) < 0.05 &&
	            *(const double*)df_array_at(&read, read.count - 1) > 119.0;
	for (size_t i = 1; i < read.count && even; ++i)
	{
		const double prev = *(const double*)df_array_at(&read, i - 1);
		const double cur = *(const double*)df_array_at(&read, i);
		even = (cur - prev) < (120.0 / (double)DF_FACES_VIDEO_SLICES * 2.0);
	}
	df_expect_bool_eq(t, true, even, "evenly, from its start to its end", __FILE__, __LINE__);

	fill_every_key(&keys, 6000.0, 3.4);
	df_array_clear(&read);
	(void)df_faces_read_video_slices(6000.0, video_slice_reader, &ctx, DF_FACES_VIDEO_SLICES);
	df_expect_size_eq(t, DF_FACES_VIDEO_SLICES, read.count,
	                  "a film with key frames seconds apart is read no more than 256 times", __FILE__, __LINE__);

	df_array_clear(&keys);
	*(double*)df_array_push(&keys) = 0.0;
	df_array_clear(&read);
	(void)df_faces_read_video_slices(5.0, video_slice_reader, &ctx, DF_FACES_VIDEO_SLICES);
	df_expect_size_eq(t, 1, read.count, "a clip with one key frame is read once", __FILE__, __LINE__);

	fill_every_key(&keys, 10.0, 1.0);
	df_array_clear(&read);
	(void)df_faces_read_video_slices(0.0, video_slice_reader, &ctx, DF_FACES_VIDEO_SLICES);
	df_expect_size_eq(t, 10, read.count, "one whose length is not known is read a key frame at a time", __FILE__,
	                  __LINE__);

	int32_t calls = 0;
	(void)df_faces_read_video_slices(30.0, video_repeat_reader, &calls, DF_FACES_VIDEO_SLICES);
	df_expect_bool_eq(t, true, calls <= DF_FACES_VIDEO_SLICES,
	                  "a reader that answers one time over and over still ends", __FILE__, __LINE__);

	df_array_free(&read);
	df_array_free(&keys);
}

static bool seen_equals_2(const df_array* seen, df_faces_time_span s0, df_faces_time_span s1)
{
	if (seen->count != 2)
	{
		return false;
	}
	const df_faces_time_span* a = df_array_at(seen, 0);
	const df_faces_time_span* b = df_array_at(seen, 1);
	return a->start == s0.start && a->end == s0.end && b->start == s1.start && b->end == s1.end;
}

static bool seen_equals_1(const df_array* seen, df_faces_time_span s0)
{
	if (seen->count != 1)
	{
		return false;
	}
	const df_faces_time_span* a = df_array_at(seen, 0);
	return a->start == s0.start && a->end == s0.end;
}

/* docs/faces.md#33-videos: a video's frames make one record - each person once, by the clearest face of theirs, with
   the parts of the video they were seen in - and two faces in one frame are two people. */
static void should_make_one_record_of_a_videos_frames(dd_test* t)
{
	const df_rectd left = {0.1, 0.2, 0.2, 0.3};
	const df_rectd right = {0.6, 0.2, 0.2, 0.3};

	df_faces_video_frame frames[10];
	for (int32_t i = 0; i < 10; ++i)
	{
		frames[i].time = (double)i;
		df_faces_record_init(&frames[i].found);
		frames[i].found.extent = (ld_size){1280, 720};
	}

	/* One person in frames 0 to 4 but 3, gone for 5 and 6, back for 7 to 9, and clearest in 8; another beside them from
	   1 to 8; a face no hash describes; and in frame 6 two faces alike to one first seen in frame 5. */
	const int32_t left_frames[] = {0, 1, 2, 4, 7, 8, 9};
	for (size_t k = 0; k < sizeof left_frames / sizeof left_frames[0]; ++k)
	{
		const int32_t idx = left_frames[k];
		const df_faces_vector v = axis_vector(3, 0.05f, 100 + idx);
		*(df_faces_found_face*)df_array_push(&frames[idx].found.faces) = face_like(&v, left, true);
	}
	((df_faces_found_face*)df_array_last(&frames[8].found.faces))->eye_distance = 120;

	for (int32_t i = 1; i <= 8; ++i)
	{
		const df_faces_vector v = axis_vector(9, 0.05f, 200 + i);
		*(df_faces_found_face*)df_array_push(&frames[i].found.faces) = face_like(&v, right, true);
	}
	const df_faces_vector bv = axis_vector(20, 0.05f, 1);
	df_faces_found_face blank = face_like(&bv, (df_rectd){0.4, 0.6, 0.1, 0.1}, true);
	memset(&blank.hash, 0, sizeof blank.hash);
	*(df_faces_found_face*)df_array_push(&frames[5].found.faces) = blank;

	const df_faces_vector v300 = axis_vector(15, 0.05f, 300);
	const df_faces_vector v301 = axis_vector(15, 0.05f, 301);
	const df_faces_vector v302 = axis_vector(15, 0.05f, 302);
	*(df_faces_found_face*)df_array_push(&frames[5].found.faces) = face_like(&v300, (df_rectd){0.4, 0.6, 0.1, 0.1},
	                                                                         true);
	*(df_faces_found_face*)df_array_push(&frames[6].found.faces) = face_like(&v301, (df_rectd){0.4, 0.6, 0.1, 0.1},
	                                                                         true);
	*(df_faces_found_face*)df_array_push(&frames[6].found.faces) = face_like(&v302, (df_rectd){0.1, 0.6, 0.1, 0.1},
	                                                                         true);

	df_faces_record merged;
	df_faces_record_init(&merged);
	DD_EXPECT_OK(t, df_faces_merge_video_frames((df_faces_video_frame_view){frames, 10}, 10.0, df_faces_defaults(),
	                                            &merged));
	df_expect_bool_eq(t, true, merged.video && merged.status == DF_FACES_RECORD_READ, "a video's record", __FILE__,
	                  __LINE__);
	df_expect_i32_eq(t, 1280, merged.extent.width, "measured on its frames", __FILE__, __LINE__);
	df_expect_size_eq(t, 4, merged.faces.count,
	                  "each person once, two alike in one frame as two, and nothing a hash does not describe", __FILE__,
	                  __LINE__);

	bool ordered = true;
	for (size_t i = 1; i < merged.faces.count; ++i)
	{
		const df_faces_found_face* prev = df_array_at(&merged.faces, i - 1);
		const df_faces_found_face* cur = df_array_at(&merged.faces, i);
		ordered = ordered && prev->time_ms <= cur->time_ms;
	}
	df_expect_bool_eq(t, true, ordered, "in the order they are seen clearest", __FILE__, __LINE__);

	const df_faces_found_face* first = NULL;
	const df_faces_found_face* beside = NULL;
	int32_t alike = 0;
	for (size_t i = 0; i < merged.faces.count; ++i)
	{
		const df_faces_found_face* f = df_array_at(&merged.faces, i);
		if (rectd_eq(f->box, left) && f->time_ms == 8000u)
		{
			first = f;
		}
		if (rectd_eq(f->box, right) && f->time_ms == 1000u)
		{
			beside = f;
		}
		if (f->time_ms >= 5000u && f->time_ms <= 6000u && f->box.y == 0.6)
		{
			alike += 1;
		}
	}
	df_expect_bool_eq(t, true, first != NULL, "the first by their clearest face, in frame 8", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  first != NULL &&
	                      seen_equals_2(&first->seen, (df_faces_time_span){0, 4500}, (df_faces_time_span){6500, 10000}),
	                  "seen until a frame read after the last with them, through one read without them, and again",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, beside != NULL && seen_equals_1(&beside->seen, (df_faces_time_span){500, 8500}),
	                  "the one beside them, seen throughout", __FILE__, __LINE__);
	df_expect_i32_eq(t, 2, alike, "two faces alike in one frame are two people", __FILE__, __LINE__);

	df_faces_record_free(&merged);
	for (int32_t i = 0; i < 10; ++i)
	{
		df_faces_record_free(&frames[i].found);
	}

	/* Turned away where they stood a frame before, someone is still themselves at a lower likeness; the same likeness
	   elsewhere in the picture is someone else. */
	const df_faces_vector a = axis_vector(3, 0.02f, 400);
	const df_faces_vector a401 = axis_vector(30, 0.02f, 401);
	const df_faces_vector a402 = axis_vector(40, 0.02f, 402);
	const df_faces_vector b401 = alike_to(&a, &a401, 0.5f);
	const df_faces_vector b402 = alike_to(&a, &a402, 0.5f);
	df_faces_video_frame turning[3];
	for (int32_t i = 0; i < 3; ++i)
	{
		turning[i].time = (double)i;
		df_faces_record_init(&turning[i].found);
	}
	*(df_faces_found_face*)df_array_push(&turning[0].found.faces) = face_like(&a, left, true);
	*(df_faces_found_face*)df_array_push(&turning[1].found.faces) = face_like(&b401, left, true);
	*(df_faces_found_face*)df_array_push(&turning[2].found.faces) = face_like(&b402, right, true);
	df_faces_record turned_merged;
	df_faces_record_init(&turned_merged);
	(void)df_faces_merge_video_frames((df_faces_video_frame_view){turning, 3}, 3.0, df_faces_defaults(),
	                                  &turned_merged);
	df_expect_size_eq(t, 2, turned_merged.faces.count,
	                  "someone turning where they stood is one person; a like face elsewhere another", __FILE__,
	                  __LINE__);
	df_faces_record_free(&turned_merged);
	for (int32_t i = 0; i < 3; ++i)
	{
		df_faces_record_free(&turning[i].found);
	}

	/* Glimpsed once and unclear where frames read either side would have shown it again, a face is the detector's
	   mistake; clear, or in a video read seconds apart, it is kept. */
	df_faces_video_frame close_frames[5];
	for (int32_t i = 0; i < 5; ++i)
	{
		close_frames[i].time = (double)i * 0.2;
		df_faces_record_init(&close_frames[i].found);
	}
	const df_faces_vector c600 = axis_vector(50, 0.02f, 600);
	const df_faces_vector c601 = axis_vector(60, 0.02f, 601);
	*(df_faces_found_face*)df_array_push(&close_frames[2].found.faces) = face_like(&c600, left, false);
	*(df_faces_found_face*)df_array_push(&close_frames[2].found.faces) = face_like(&c601, right, true);
	df_faces_record glimpsed;
	df_faces_record_init(&glimpsed);
	(void)df_faces_merge_video_frames((df_faces_video_frame_view){close_frames, 5}, 1.0, df_faces_defaults(),
	                                  &glimpsed);
	df_expect_bool_eq(t, true,
	                  glimpsed.faces.count == 1 &&
	                      rectd_eq(((df_faces_found_face*)df_array_at(&glimpsed.faces, 0))->box, right),
	                  "an unclear face glimpsed once is left out, a clear one kept", __FILE__, __LINE__);
	df_faces_record_free(&glimpsed);
	for (int32_t i = 0; i < 5; ++i)
	{
		df_faces_record_free(&close_frames[i].found);
	}

	df_faces_video_frame sparse[3];
	for (int32_t i = 0; i < 3; ++i)
	{
		sparse[i].time = (double)i * 30.0;
		df_faces_record_init(&sparse[i].found);
	}
	const df_faces_vector c602 = axis_vector(50, 0.02f, 602);
	*(df_faces_found_face*)df_array_push(&sparse[1].found.faces) = face_like(&c602, left, false);
	df_faces_record sparse_merged;
	df_faces_record_init(&sparse_merged);
	(void)df_faces_merge_video_frames((df_faces_video_frame_view){sparse, 3}, 90.0, df_faces_defaults(),
	                                  &sparse_merged);
	df_expect_size_eq(t, 1, sparse_merged.faces.count,
	                  "and an unclear one seen once where the frames read are far apart", __FILE__, __LINE__);
	df_faces_record_free(&sparse_merged);
	for (int32_t i = 0; i < 3; ++i)
	{
		df_faces_record_free(&sparse[i].found);
	}

	/* The clearest, where a crowd holds more than a record keeps. */
	df_faces_video_frame crowd[1];
	crowd[0].time = 0.0;
	df_faces_record_init(&crowd[0].found);
	for (int32_t i = 0; i < 70; ++i)
	{
		const df_faces_vector cv = axis_vector(i, 0.01f, 500 + i);
		df_faces_found_face cf = face_like(&cv, (df_rectd){0.01 * (double)i, 0.5, 0.01, 0.01}, true);
		cf.eye_distance = (uint16_t)(30 + i);
		*(df_faces_found_face*)df_array_push(&crowd[0].found.faces) = cf;
	}
	df_faces_record kept;
	df_faces_record_init(&kept);
	(void)df_faces_merge_video_frames((df_faces_video_frame_view){crowd, 1}, 1.0, df_faces_defaults(), &kept);
	df_expect_i32_eq(t, df_faces_defaults()->max_faces, (int32_t)kept.faces.count, "a record keeps 64 faces", __FILE__,
	                 __LINE__);
	bool all_clearest = true;
	for (size_t i = 0; i < kept.faces.count; ++i)
	{
		if (((const df_faces_found_face*)df_array_at(&kept.faces, i))->eye_distance < 36u)
		{
			all_clearest = false;
		}
	}
	df_expect_bool_eq(t, true, all_clearest, "the clearest", __FILE__, __LINE__);
	df_faces_record_free(&kept);
	df_faces_record_free(&crowd[0].found);

	df_faces_video_frame broken[2];
	for (int32_t i = 0; i < 2; ++i)
	{
		broken[i].time = (double)i;
		df_faces_record_init(&broken[i].found);
		broken[i].found.status = DF_FACES_RECORD_UNDECODABLE;
	}
	df_faces_record broken_merged;
	df_faces_record_init(&broken_merged);
	(void)df_faces_merge_video_frames((df_faces_video_frame_view){broken, 2}, 2.0, df_faces_defaults(), &broken_merged);
	df_expect_bool_eq(t, true, broken_merged.status == DF_FACES_RECORD_UNDECODABLE,
	                  "a video none of whose frames decoded is undecodable", __FILE__, __LINE__);
	df_faces_record_free(&broken_merged);
	df_faces_record_init(&broken_merged);
	(void)df_faces_merge_video_frames((df_faces_video_frame_view){NULL, 0}, 2.0, df_faces_defaults(), &broken_merged);
	df_expect_bool_eq(t, true, broken_merged.status == DF_FACES_RECORD_UNDECODABLE, "as is one with no frame read",
	                  __FILE__, __LINE__);
	df_faces_record_free(&broken_merged);
	for (int32_t i = 0; i < 2; ++i)
	{
		df_faces_record_free(&broken[i].found);
	}
}

static void should_read_a_pictures_faces_into_its_record(dd_test* t)
{
	mug_detector* detector = df_faces_make_detector();
	mug_embedder* embedder = df_faces_make_embedder();
	if (!df_expect_bool_eq(t, true, embedder != NULL, "the network loads", __FILE__, __LINE__))
	{
		df_faces_destroy_detector(detector);
		return;
	}

	uint8_t sample_buf[DF_PATH_CAP];
	const dd_string sample_path = face_sample(df_cs("test.jpg"), dd_slice_of(sample_buf, sizeof sample_buf));
	df_image* portrait = decode_picture(sample_path, false, (ld_size){0, 0});
	if (!df_expect_bool_eq(t, true, portrait != NULL, "libfacedetection's portrait decodes", __FILE__, __LINE__))
	{
		df_faces_destroy_embedder(embedder);
		df_faces_destroy_detector(detector);
		return;
	}

	dd_arena scratch;
	df_faces_init_scratch(&scratch);
	df_faces_record record;
	df_faces_record_init(&record);
	const df_faces_named_region_view no_reg = {NULL, 0};
	DD_EXPECT_OK(t, df_faces_read_record(detector, embedder, &scratch, portrait, no_reg, df_faces_defaults(), &record));
	if (df_expect_size_eq(t, 1, record.faces.count, "one face", __FILE__, __LINE__))
	{
		df_expect_u32_eq(t, df_faces_model_id(), record.model, "measured by this build", __FILE__, __LINE__);
		const df_faces_found_face* rf0 = df_array_at(&record.faces, 0);
		df_expect_bool_eq(t, true, !df_faces_hash_is_empty(&rf0->hash), "embedded", __FILE__, __LINE__);

		/* The same picture decoded smaller is the same person, and the same face. */
		df_image* smaller = decode_picture(sample_path, false, (ld_size){160, 160});
		df_faces_record again;
		df_faces_record_init(&again);
		DD_EXPECT_OK(t,
		             df_faces_read_record(detector, embedder, &scratch, smaller, no_reg, df_faces_defaults(), &again));
		if (df_expect_size_eq(t, 1, again.faces.count, "found again", __FILE__, __LINE__))
		{
			const df_faces_found_face* af0 = df_array_at(&again.faces, 0);
			const float s = df_faces_similarity_hash(&rf0->hash, &af0->hash);
			df_expect_bool_eq(t, true, s >= df_faces_defaults()->similar, "the same face resembles itself", __FILE__,
			                  __LINE__);
			expect_same_area(t, rf0->box, af0->box, "and is in the same place", 0.03, __FILE__, __LINE__);
		}
		df_faces_record_free(&again);
		df_image_release(smaller);

		/* A named region where the detector found nothing is looked in again; one over the face is that face. */
		const df_faces_named_region regions[] = {{df_intern(df_cs("Portrait")), rf0->box}};
		const df_faces_named_region_view reg_view = {regions, 1};
		df_faces_record named;
		df_faces_record_init(&named);
		DD_EXPECT_OK(t, df_faces_read_record(detector, embedder, &scratch, portrait, reg_view, df_faces_defaults(),
		                                     &named));
		df_expect_size_eq(t, 1, named.faces.count, "a region over a found face adds none", __FILE__, __LINE__);
		df_array matched;
		df_array_init(&matched, sizeof(int32_t));
		DD_EXPECT_OK(t, df_faces_match_regions(reg_view,
		                                       (df_faces_found_face_view){(const df_faces_found_face*)named.faces.p,
		                                                                  named.faces.count},
		                                       &matched));
		if (matched.count >= 1)
		{
			df_expect_i32_eq(t, 0, *(const int32_t*)df_array_at(&matched, 0), "the region is the face", __FILE__,
			                 __LINE__);
		}
		df_array_free(&matched);
		df_faces_record_free(&named);
	}

	df_faces_record nothing;
	df_faces_record_init(&nothing);
	(void)df_faces_read_record(detector, embedder, &scratch, NULL, no_reg, df_faces_defaults(), &nothing);
	df_expect_bool_eq(t, true, nothing.status == DF_FACES_RECORD_UNDECODABLE, "no picture reads as undecodable",
	                  __FILE__, __LINE__);

	df_faces_record_free(&nothing);
	df_faces_record_free(&record);
	dd_arena_free(&scratch);
	df_image_release(portrait);
	df_faces_destroy_embedder(embedder);
	df_faces_destroy_detector(detector);
}

static void should_recover_small_faces_without_replacing_primary_detections(dd_test* t)
{
	uint8_t sample_buf[DF_PATH_CAP];
	df_image* group = decode_picture(face_sample(df_cs("test2.jpg"), dd_slice_of(sample_buf, sizeof sample_buf)), false,
	                                 (ld_size){0, 0});
	if (!df_expect_bool_eq(t, true, group != NULL && draw_pixel_is_packed(group->pixels.format),
	                       "the group photo decodes", __FILE__, __LINE__))
	{
		df_image_release(group);
		return;
	}

	const ld_size extent = {1200, 900};
	df_image* scene = df_image_create(group->pixels.format, extent.width, extent.height);
	if (!df_expect_bool_eq(t, true, scene != NULL, "a larger picture to place the group in", __FILE__, __LINE__))
	{
		df_image_release(group);
		return;
	}
	(void)draw_surface_clear(scene->pixels, 0xFF808080u);
	const int32_t w = group->pixels.width;
	const int32_t h = group->pixels.height;
	const int32_t x = (extent.width - w) / 2;
	const int32_t y = (extent.height - h) / 2;
	for (int32_t row = 0; row < h; ++row)
	{
		memcpy(scene->pixels.pixels + (ptrdiff_t)(y + row) * scene->pixels.stride + (size_t)x * 4u,
		       group->pixels.pixels + (ptrdiff_t)row * group->pixels.stride, (size_t)w * 4u);
	}

	mug_detector* detector = df_faces_make_detector();
	mug_embedder* embedder = df_faces_make_embedder();
	df_faces_tuning tuning = *df_faces_defaults();
	tuning.detector_edge = 384;
	dd_arena scratch;
	df_faces_init_scratch(&scratch);

	df_faces_set original;
	df_faces_set first;
	df_faces_set_init(&original);
	df_faces_set_init(&first);
	DD_EXPECT_OK(t, df_faces_find(detector, &scratch, group, df_faces_defaults(), &original));
	DD_EXPECT_OK(t, df_faces_find(detector, &scratch, scene, &tuning, &first));
	df_expect_bool_eq(t, true, first.faces.count > 0 && first.faces.count < original.faces.count,
	                  "the smaller plane has enough evidence to try again, but misses some faces", __FILE__, __LINE__);

	df_faces_record record;
	df_faces_record_init(&record);
	const df_faces_named_region_view no_reg = {NULL, 0};
	DD_EXPECT_OK(t, df_faces_read_record(detector, embedder, &scratch, scene, no_reg, &tuning, &record));
	df_expect_size_eq(t, original.faces.count, record.faces.count, "each face is found once after the second look",
	                  __FILE__, __LINE__);

	for (size_t i = 0; i < original.faces.count; ++i)
	{
		const df_faces_face* f = df_array_at(&original.faces, i);
		const df_rectd box = {(f->bounds.x + (double)x) / (double)extent.width,
		                      (f->bounds.y + (double)y) / (double)extent.height, f->bounds.width / (double)extent.width,
		                      f->bounds.height / (double)extent.height};
		bool found_match = false;
		for (size_t j = 0; j < record.faces.count; ++j)
		{
			const df_faces_found_face* ff = df_array_at(&record.faces, j);
			if (box_overlap(box, ff->box) > 0.5)
			{
				found_match = true;
				break;
			}
		}
		df_expect_bool_eq(t, true, found_match, "the recovered face is in the right place", __FILE__, __LINE__);
	}

	const size_t check_count = df_min_size(first.faces.count, record.faces.count);
	for (size_t i = 0; i < check_count; ++i)
	{
		const df_faces_face* fi = df_array_at(&first.faces, i);
		const df_faces_found_face* ri = df_array_at(&record.faces, i);
		df_faces_vector v;
		memset(&v, 0, sizeof v);
		df_expect_bool_eq(t, true, df_faces_embed(embedder, &scratch, scene, fi->marks, &v, df_faces_defaults()),
		                  "the first detection embeds", __FILE__, __LINE__);
		const df_faces_hash qv = df_faces_quantize(&v);
		df_expect_bool_eq(t, true, df_faces_hash_eq(&ri->hash, &qv),
		                  "the initial face's exact signature and position survive", __FILE__, __LINE__);
	}

	df_faces_record_free(&record);
	df_faces_set_free(&first);
	df_faces_set_free(&original);
	dd_arena_free(&scratch);
	df_faces_destroy_embedder(embedder);
	df_faces_destroy_detector(detector);
	df_image_release(scene);
	df_image_release(group);
}

static void should_keep_faces_in_the_store_by_picture(dd_test* t)
{
	const df_faces_vector a = axis_vector(5, 0.05f, 11);
	const df_faces_vector b = axis_vector(40, 0.05f, 12);
	const df_faces_vector c = axis_vector(5, 0.05f, 13);
	const dd_string first = df_intern(df_cs("C:\\pictures\\one.jpg"));
	const dd_string second = df_intern(df_cs("C:\\pictures\\two.jpg"));

	df_faces_record r1;
	df_faces_record r2;
	df_faces_record_init(&r1);
	df_faces_record_init(&r2);
	r1.model = df_faces_model_id();
	*(df_faces_found_face*)df_array_push(&r1.faces) = face_like(&a, (df_rectd){0.1, 0.1, 0.2, 0.2}, true);
	*(df_faces_found_face*)df_array_push(&r1.faces) = face_like(&b, (df_rectd){0.6, 0.1, 0.2, 0.2}, true);
	r2.model = df_faces_model_id();
	*(df_faces_found_face*)df_array_push(&r2.faces) = face_like(&c, (df_rectd){0.4, 0.4, 0.2, 0.2}, true);

	df_face_store* store = df_face_store_create();
	if (!df_expect_bool_eq(t, true, store != NULL, "store created", __FILE__, __LINE__))
	{
		df_faces_record_free(&r2);
		df_faces_record_free(&r1);
		return;
	}
	df_face_store_add(store, first, &r1);
	df_face_store_add(store, second, &r2);
	df_face_store_publish(store);

	df_expect_u32_eq(t, 3u, df_face_store_face_count(store), "three faces", __FILE__, __LINE__);
	uint32_t run1 = 0;
	uint32_t run2 = 0;
	df_expect_bool_eq(t, true, df_face_store_find(store, first, &run1) && df_face_store_find(store, second, &run2),
	                  "found by picture", __FILE__, __LINE__);
	uint32_t face_idx = 0;
	df_expect_bool_eq(t, true, df_face_store_face_at(store, first, 1, &face_idx) && face_idx == 1u,
	                  "a face by its picture and position", __FILE__, __LINE__);

	const df_faces_hash qa = df_faces_quantize(&a);
	df_array similar;
	df_array_init(&similar, sizeof(df_scored_face));
	DD_EXPECT_OK(t, df_faces_similar_faces(store, &qa, df_faces_defaults()->similar, &similar));
	if (df_expect_size_eq(t, 2, similar.count, "the face and its likeness, not the other face", __FILE__, __LINE__))
	{
		df_expect_u32_eq(t, 0u, ((const df_scored_face*)df_array_at(&similar, 0))->face, "itself strongest", __FILE__,
		                 __LINE__);
		df_expect_u32_eq(t, 2u, ((const df_scored_face*)df_array_at(&similar, 1))->face,
		                 "then its likeness in the other picture", __FILE__, __LINE__);
	}

	/* A new record replaces the picture's run, and the old one is compared with nothing. */
	((df_faces_found_face*)df_array_at(&r1.faces, 0))->flags |= (uint8_t)DF_FACES_FLAG_HIDDEN;
	df_face_store_add(store, first, &r1);
	df_face_store_publish(store);
	df_expect_u32_eq(t, 5u, df_face_store_face_count(store), "appended, never moved", __FILE__, __LINE__);
	df_faces_record rec_first;
	df_faces_record_init(&rec_first);
	df_expect_bool_eq(t, true,
	                  df_face_store_record(store, first, &rec_first) && rec_first.faces.count >= 1 &&
	                      df_faces_found_face_is_hidden(df_array_at(&rec_first.faces, 0)),
	                  "the picture's record is the new one", __FILE__, __LINE__);
	df_faces_record_free(&rec_first);

	df_array_clear(&similar);
	DD_EXPECT_OK(t, df_faces_similar_faces(store, &qa, df_faces_defaults()->similar, &similar));
	df_expect_size_eq(t, 2, similar.count, "the replaced faces are not found", __FILE__, __LINE__);

	df_face_store_retire(store, second);
	df_expect_bool_eq(t, false, df_face_store_find(store, second, &run2), "a retired picture has no faces", __FILE__,
	                  __LINE__);

	df_array_free(&similar);
	df_face_store_release(store);
	df_faces_record_free(&r2);
	df_faces_record_free(&r1);
}

static dd_string numbered_picture(uint32_t i)
{
	uint8_t buf[64];
	const int len = snprintf((char*)buf, sizeof buf, "C:\\pictures\\%u.jpg", i);
	return df_intern((dd_string){buf, (size_t)len});
}

static void should_find_each_pictures_latest_faces_as_the_store_grows(dd_test* t)
{
	enum
	{
		PICTURES = 1000
	};
	df_face_store* store = df_face_store_create();
	df_faces_record record;
	df_faces_record_init(&record);
	uint32_t run = 0;
	df_expect_bool_eq(t, false, df_face_store_find(store, numbered_picture(0), &run), "an empty store has no picture",
	                  __FILE__, __LINE__);
	for (uint32_t i = 0; i < PICTURES; ++i)
	{
		record.stamp = (int64_t)i;
		(void)df_face_store_add(store, numbered_picture(i), &record);
		if (i % 3u == 0)
		{
			df_face_store_retire(store, numbered_picture(i));
		}
		if (i % 6u == 0)
		{
			record.stamp = (int64_t)i + PICTURES;
			(void)df_face_store_add(store, numbered_picture(i), &record);
		}
	}

	uint32_t wrong = 0;
	for (uint32_t i = 0; i < PICTURES; ++i)
	{
		const bool kept = i % 3u != 0 || i % 6u == 0;
		const int64_t stamp = (int64_t)i + (i % 6u == 0 ? PICTURES : 0);
		const bool found = df_face_store_find(store, numbered_picture(i), &run);
		if (found != kept || (found && df_face_store_run(store, run)->stamp != stamp))
		{
			++wrong;
		}
	}
	df_expect_u32_eq(t, 0u, wrong, "pictures answered with another's faces, or stale ones", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_face_store_find(store, numbered_picture(PICTURES), &run), "no picture never added",
	                  __FILE__, __LINE__);
	df_faces_record_free(&record);
	df_face_store_release(store);
}

static void should_gather_the_people_of_each_picture(dd_test* t)
{
	df_overview* o = df_overview_create_for_test();
	const dd_string one = df_cs("C:\\pictures\\one.jpg");
	const dd_string two = df_cs("C:\\pictures\\two.jpg");
	const dd_string three = df_cs("C:\\pictures\\three.jpg");
	df_test_add_picture_person(o, one, 7, false);
	df_test_add_picture_person(o, two, 2, true);
	df_test_add_picture_person(o, one, 3, true);
	df_test_add_picture_person(o, one, 7, true);
	df_test_add_picture_person(o, one, 3, false);

	df_picture_people people = df_overview_find_picture_people(o, one);
	if (df_expect_size_eq(t, 2, people.count, "each person once", __FILE__, __LINE__))
	{
		df_expect_bool_eq(t, true, people.p[0].person == 3 && people.p[1].person == 7, "in people order", __FILE__,
		                  __LINE__);
		df_expect_bool_eq(t, true, people.p[0].confirmed && people.p[1].confirmed, "confirmed wins over suggested",
		                  __FILE__, __LINE__);
	}
	people = df_overview_find_picture_people(o, two);
	df_expect_bool_eq(t, true, people.count == 1 && people.p[0].person == 2, "the other picture's person", __FILE__,
	                  __LINE__);
	df_expect_size_eq(t, 0, df_overview_find_picture_people(o, three).count, "nobody in a picture not listed", __FILE__,
	                  __LINE__);
	df_overview_release(o);
}

static void pack_test_face_record(int64_t stamp, df_array* out_bytes)
{
	df_faces_record r;
	df_faces_record_init(&r);
	r.model = df_faces_model_id();
	r.stamp = stamp;
	const df_faces_vector v = axis_vector(5, 0.05f, 11);
	*(df_faces_found_face*)df_array_push(&r.faces) = face_like(&v, (df_rectd){0.1, 0.1, 0.2, 0.2}, true);
	(void)df_faces_pack_record(&r, out_bytes);
	df_faces_record_free(&r);
}

/* docs/faces.md#32-the-scan: the scan puts away the faces of a picture the index no longer holds, so no page or group
   shows a face whose picture is gone, and leaves those of a picture it holds. */
static void should_put_away_the_faces_of_pictures_the_index_no_longer_holds(dd_test* t)
{
	struct
	{
		df_index_state index;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t folder_buf[DF_PATH_CAP];
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string folder = df_test_temps_next_folder(df_cs("faces-gone"), dd_slice_of(folder_buf, sizeof folder_buf));
	const dd_string path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(path_buf, sizeof path_buf));
	/* Place the file inside folder so index_roots(folder) indexes it. */
	const dd_string path_in_folder = intern_combine_path(folder, sys_path_file_name(path));
	copy_fixture_file(t, df_cs("Test.jpg"), path_in_folder);

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache locations;
	df_location_cache_init(&locations);
	df_index_state_init(&storage->index, &locations);

	df_index_roots roots;
	df_index_roots_init(&roots);
	*(dd_string*)df_array_push(&roots.folders) = df_intern(folder);
	df_index_state_index_roots(&storage->index, &roots, (dd_view_string){NULL, 0});
	df_index_state_index_folders(&storage->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_cache_load_complete(&storage->index);
	df_index_state_scan_uncached(&storage->index, &df_test_cancel, df_test_cancel_gen);

	df_index_file item;
	memset(&item, 0, sizeof item);
	df_expect_bool_eq(t, true, df_index_state_find_item(&storage->index, path_in_folder, &item), "item indexed",
	                  __FILE__, __LINE__);

	df_array r_live;
	df_array r_gone;
	df_array_init(&r_live, sizeof(uint8_t));
	df_array_init(&r_gone, sizeof(uint8_t));
	pack_test_face_record(item.file_modified, &r_live);
	const txt_day old_day = {.year = 2020, .month = 1, .day = 1};
	pack_test_face_record((int64_t)txt_date_from_day(old_day).intervals, &r_gone);

	const dd_string gone = intern_combine_path(folder, df_cs("gone.jpg"));
	df_face_search* search = storage->index.faces;
	df_face_search_configure(search, true, true, false);
	df_face_search_load(search, path_in_folder, df_array_bytes(&r_live));
	df_face_search_load(search, gone, df_array_bytes(&r_gone));
	df_face_search_loaded(search);
	df_face_search_start_scan(search);

	const df_face_store* store = df_face_search_store(search);
	uint32_t dummy_run = 0;
	df_expect_bool_eq(t, true, store != NULL && df_face_store_find(store, path_in_folder, &dummy_run),
	                  "the picture the index holds keeps its faces", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, store != NULL && df_face_store_find(store, gone, &dummy_run),
	                  "the one it no longer holds has them put away", __FILE__, __LINE__);
	df_expect_u32_eq(t, 1u, df_face_search_progress(search).done, "with nothing left to read", __FILE__, __LINE__);

	df_face_store_release(store);
	df_array_free(&r_gone);
	df_array_free(&r_live);
	df_index_roots_free(&roots);
	df_index_state_free(&storage->index);
	df_location_cache_free(&locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

/* docs/faces.md#31-turning-it-on-and-off: a kind turned on while face search is on puts away what it holds and loads
   it again, and the scan reads the collection afresh - also where a pass was already waiting to run. That pass, for the
   session that was put away, reads nothing; it must not forget the pass the new session asked for while it waited. */
static void should_scan_for_a_kind_turned_on_while_a_pass_waits_to_run(dd_test* t)
{
	const uint64_t networks_before = df_memory_usage_now(DF_MEMORY_FACE_NETWORKS).live_bytes;
	uint8_t folder_buf[DF_PATH_CAP];
	const dd_string folder = df_test_temps_next_folder(df_cs("faces-turn-on-again"),
	                                                   dd_slice_of(folder_buf, sizeof folder_buf));
	const dd_string dst = intern_combine_path(folder, df_cs("Test.jpg"));
	copy_fixture_file(t, df_cs("Test.jpg"), dst);

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache locations;
	df_location_cache_init(&locations);
	df_index_state index;
	df_index_state_init(&index, &locations);

	df_index_roots roots;
	df_index_roots_init(&roots);
	*(dd_string*)df_array_push(&roots.folders) = df_intern(folder);
	df_index_state_index_roots(&index, &roots, (dd_view_string){NULL, 0});
	df_index_state_index_folders(&index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_cache_load_complete(&index);
	df_index_state_scan_uncached(&index, &df_test_cancel, df_test_cancel_gen);

	/* Defer queued face passes so the first pass waits while turn_on/loaded/start_scan run, while worker tasks run inline. */
	df_async_set_mode(DF_ASYNC_INLINE);
	df_async_defer_queue_for_tests(DF_QUEUE_FACES, true);
	df_face_search* search = index.faces;
	df_face_search_configure(search, true, false, false);
	df_face_search_loaded(search);
	/* What turning videos on does: resumes, which asks for a pass, then asks for the other kind... */
	df_face_search_pause(search, false);
	df_face_search_turn_on(search, true, true);
	/* ...and what the database's task does once it has loaded the records: its pass finds the first still waiting. */
	df_face_search_loaded(search);
	df_face_search_start_scan(search);

	df_async_defer_queue_for_tests(DF_QUEUE_FACES, false);

	(void)df_async_drain(10000);

	const df_scan_progress prog = df_face_search_progress(search);
	df_expect_u32_eq(t, 1u, prog.eligible, "the collection's picture is counted", __FILE__, __LINE__);
	df_expect_u32_eq(t, 1u, prog.done, "and read by the pass the new session asked for", __FILE__, __LINE__);
	df_expect_u64_eq(t, networks_before, df_memory_usage_now(DF_MEMORY_FACE_NETWORKS).live_bytes,
	                 "whose end frees the networks", __FILE__, __LINE__);

	df_index_roots_free(&roots);
	df_index_state_free(&index);
	df_location_cache_free(&locations);
	df_async_set_mode(prev_mode);
}

/* A video of `frames` a second apiece - each a picture of `extent`, or grey where there is none - written as YUV4MPEG2,
   which FFmpeg reads with no encoder, every frame a key frame. */
static void write_y4m(dd_test* t, dd_string path, const df_image* const* frames, size_t frame_count, ld_size extent)
{
	df_array out;
	df_array_init(&out, sizeof(uint8_t));
	char hdr[128];
	const int hn = snprintf(hdr, sizeof hdr, "YUV4MPEG2 W%d H%d F1:1 Ip A1:1 C420jpeg\n", extent.width, extent.height);
	(void)df_array_append(&out, dd_view_u8_make((const uint8_t*)hdr, (size_t)hn));

	const size_t luma = (size_t)extent.width * (size_t)extent.height;
	const size_t chroma = luma / 4u;
	uint8_t* y = dd_alloc(df_alloc(), luma);
	uint8_t* u = dd_alloc(df_alloc(), chroma);
	uint8_t* v = dd_alloc(df_alloc(), chroma);
	if (y == NULL || u == NULL || v == NULL)
	{
		dd_free(df_alloc(), y, luma);
		dd_free(df_alloc(), u, chroma);
		dd_free(df_alloc(), v, chroma);
		df_array_free(&out);
		return;
	}

	for (size_t fi = 0; fi < frame_count; ++fi)
	{
		memset(y, 128, luma);
		memset(u, 128, chroma);
		memset(v, 128, chroma);

		const df_image* frame = frames[fi];
		if (frame != NULL)
		{
			for (int32_t row = 0; row < extent.height; ++row)
			{
				for (int32_t x = 0; x < extent.width; ++x)
				{
					const uint8_t* p = frame->pixels.pixels + (ptrdiff_t)row * frame->pixels.stride + (size_t)x * 4u;
					const double r = (double)p[2];
					const double g = (double)p[1];
					const double b = (double)p[0];
					y[(size_t)row * (size_t)extent.width + (size_t)x] = (uint8_t)llround(
						16.0 + (65.481 * r + 128.553 * g + 24.966 * b) / 255.0);
				}
			}

			for (int32_t row = 0; row < extent.height / 2; ++row)
			{
				for (int32_t x = 0; x < extent.width / 2; ++x)
				{
					double sum_r = 0.0;
					double sum_g = 0.0;
					double sum_b = 0.0;
					for (int32_t dy = 0; dy < 2; ++dy)
					{
						for (int32_t dx = 0; dx < 2; ++dx)
						{
							const uint8_t* p = frame->pixels.pixels + (ptrdiff_t)(row * 2 + dy) * frame->pixels.stride +
							                   (size_t)(x * 2 + dx) * 4u;
							sum_r += (double)p[2] / 4.0;
							sum_g += (double)p[1] / 4.0;
							sum_b += (double)p[0] / 4.0;
						}
					}
					const size_t at = (size_t)row * (size_t)(extent.width / 2) + (size_t)x;
					u[at] = (uint8_t)llround(128.0 + (-37.797 * sum_r - 74.203 * sum_g + 112.0 * sum_b) / 255.0);
					v[at] = (uint8_t)llround(128.0 + (112.0 * sum_r - 93.786 * sum_g - 18.214 * sum_b) / 255.0);
				}
			}
		}

		(void)df_array_append(&out, dd_view_u8_make((const uint8_t*)"FRAME\n", 6));
		(void)df_array_append(&out, dd_view_u8_make(y, luma));
		(void)df_array_append(&out, dd_view_u8_make(u, chroma));
		(void)df_array_append(&out, dd_view_u8_make(v, chroma));
	}

	dd_free(df_alloc(), v, chroma);
	dd_free(df_alloc(), u, chroma);
	dd_free(df_alloc(), y, luma);
	df_expect_bool_eq(t, true, df_test_write_file(path, df_array_bytes(&out)), "write y4m", __FILE__, __LINE__);
	df_array_free(&out);
}

/* docs/faces.md#33-videos: a video's faces are read from its key frames, each person once, with where they are seen,
   while face search reads videos; and a kind it does not read is put away as it loads. */
static void should_read_a_videos_faces_from_its_key_frames(dd_test* t)
{
	struct
	{
		df_index_state index;
		df_index_state photos_only;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t sample_buf[DF_PATH_CAP];
	df_image* portrait = decode_picture(face_sample(df_cs("test.jpg"), dd_slice_of(sample_buf, sizeof sample_buf)),
	                                    false, (ld_size){320, 320});
	if (!df_expect_bool_eq(t, true, portrait != NULL && draw_pixel_is_packed(portrait->pixels.format),
	                       "the portrait decodes", __FILE__, __LINE__))
	{
		df_image_release(portrait);
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}
	const ld_size extent = {portrait->pixels.width & ~1, portrait->pixels.height & ~1};

	uint8_t folder_buf[DF_PATH_CAP];
	const dd_string folder = df_test_temps_next_folder(df_cs("faces-video"),
	                                                   dd_slice_of(folder_buf, sizeof folder_buf));
	const dd_string path = intern_combine_path(folder, df_cs("clip.y4m"));
	const df_image* const frames[] = {portrait, portrait, NULL, NULL, NULL, portrait, portrait, portrait};
	write_y4m(t, path, frames, 8, extent);

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_INLINE);

	df_location_cache locations;
	df_location_cache_init(&locations);
	df_index_state_init(&storage->index, &locations);

	df_index_roots roots;
	df_index_roots_init(&roots);
	*(dd_string*)df_array_push(&roots.folders) = df_intern(folder);
	df_index_state_index_roots(&storage->index, &roots, (dd_view_string){NULL, 0});
	df_index_state_index_folders(&storage->index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_cache_load_complete(&storage->index);
	df_index_state_scan_uncached(&storage->index, &df_test_cancel, df_test_cancel_gen);

	df_face_search* search = storage->index.faces;
	df_face_search_configure(search, false, true, false);
	df_face_search_loaded(search);
	df_face_search_start_scan(search);

	const df_face_store* store = df_face_search_store(search);
	df_faces_record record;
	df_faces_record_init(&record);
	const bool has_rec = store != NULL && df_face_store_record(store, path, &record);
	if (df_expect_bool_eq(t, true, has_rec, "the video is read", __FILE__, __LINE__))
	{
		df_expect_bool_eq(t, true, record.video && record.status == DF_FACES_RECORD_READ, "as a video", __FILE__,
		                  __LINE__);
		if (df_expect_size_eq(t, 1, record.faces.count, "the one person in it, once", __FILE__, __LINE__))
		{
			const df_faces_found_face* rf0 = df_array_at(&record.faces, 0);
			df_expect_u32_eq(t, 0u, rf0->time_ms, "found in its first frame", __FILE__, __LINE__);
			df_expect_bool_eq(t, true,
			                  seen_equals_2(&rf0->seen, (df_faces_time_span){0, 1500},
			                                (df_faces_time_span){4500, 8000}),
			                  "seen at its start, gone, and back to its end", __FILE__, __LINE__);

			mug_detector* detector = df_faces_make_detector();
			mug_embedder* embedder = df_faces_make_embedder();
			dd_arena scratch;
			df_faces_init_scratch(&scratch);
			df_faces_record still;
			df_faces_record_init(&still);
			const df_faces_named_region_view no_reg = {NULL, 0};
			(void)df_faces_read_record(detector, embedder, &scratch, portrait, no_reg, df_faces_defaults(), &still);
			if (df_expect_size_eq(t, 1, still.faces.count, "the portrait's own face", __FILE__, __LINE__))
			{
				const df_faces_found_face* sf0 = df_array_at(&still.faces, 0);
				const float likeness = df_faces_similarity_hash(&sf0->hash, &rf0->hash);
				df_expect_bool_eq(t, true, likeness >= df_faces_defaults()->confident, "is the face its frames hold",
				                  __FILE__, __LINE__);
			}
			df_faces_record_free(&still);
			dd_arena_free(&scratch);
			df_faces_destroy_embedder(embedder);
			df_faces_destroy_detector(detector);

			df_files ff;
			if (df_files_init(&ff) == DD_OK)
			{
				df_index_file item;
				memset(&item, 0, sizeof item);
				(void)df_index_state_find_item(&storage->index, path, &item);
				const df_image* frame = df_decode_face_source(&ff, path, item.ft, true, rf0->time_ms,
				                                              (ld_size){160, 160});
				const int32_t max_dim = frame != NULL ? df_max_i32(frame->pixels.width, frame->pixels.height) : 0;
				df_expect_bool_eq(t, true, frame != NULL && max_dim == 160,
				                  "the frame a face was found in is read again to cut it from", __FILE__, __LINE__);
				df_image_release(frame);
				df_files_free(&ff);
			}

			/* Put away while videos are not read: as face search loads, a video's record is stepped over. */
			df_array packed;
			df_array_init(&packed, sizeof(uint8_t));
			(void)df_faces_pack_record(&record, &packed);
			df_index_state_init(&storage->photos_only, &locations);
			df_face_search* photo_search = storage->photos_only.faces;
			df_face_search_configure(photo_search, true, false, false);
			df_face_search_load(photo_search, path, df_array_bytes(&packed));
			df_face_search_loaded(photo_search);
			const df_face_store* pstore = df_face_search_store(photo_search);
			uint32_t dummy_run = 0;
			df_expect_bool_eq(t, false, pstore != NULL && df_face_store_find(pstore, path, &dummy_run),
			                  "a video is put away while videos are not read", __FILE__, __LINE__);
			df_face_store_release(pstore);
			df_index_state_free(&storage->photos_only);
			df_array_free(&packed);
		}
	}

	df_faces_record_free(&record);
	df_face_store_release(store);
	df_index_roots_free(&roots);
	df_index_state_free(&storage->index);
	df_location_cache_free(&locations);
	df_async_set_mode(prev_mode);
	df_image_release(portrait);
	dd_free(t->alloc, storage, sizeof *storage);
}

/* The database thread the application serves before its first walk, with no cache to open: its tasks meet a closed
   database, as they do when the cache cannot be opened, and release what they carry. */
static void scan_pace_database_starting(void)
{
	df_database_serve(df_app_database());
}

static const df_async_database_hooks scan_pace_database_hooks = {scan_pace_database_starting, NULL, NULL};

/* docs/faces.md#32-the-scan: what the workers read joins the store a few times a second, and the window is told then,
   rather than as each picture is read, which would redraw the Faces view a hundred times a second through a scan. */
static void should_tell_the_window_of_face_scan_progress_a_few_times_a_second(dd_test* t)
{
	struct
	{
		uint8_t folder_buf[DF_PATH_CAP];
		df_location_cache locations;
		df_index_state index;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	const dd_string folder = df_test_temps_next_folder(df_cs("faces-scan-pace"),
	                                                   dd_slice_of(storage->folder_buf, sizeof storage->folder_buf));
	const int32_t pictures = 80;
	for (int32_t i = 0; i < pictures; ++i)
	{
		char name[32];
		(void)snprintf(name, sizeof name, "pic_%03d.jpg", i);
		copy_fixture_file(t, df_cs("Test.jpg"), intern_combine_path(folder, df_cs(name)));
	}

	const df_async_mode prev_mode = df_async_mode_now();
	dd_error start_err;
	memset(&start_err, 0, sizeof start_err);
	(void)df_async_start(&start_err);
	df_async_set_mode(DF_ASYNC_THREADS);
	df_expect_i32_eq(t, (int32_t)DD_OK, (int32_t)df_async_serve_database(DF_QUEUE_DATABASE, &scan_pace_database_hooks),
	                 "the database is served before the walk, as the application serves it", __FILE__, __LINE__);

	df_location_cache_init(&storage->locations);
	df_index_state* index = &storage->index;
	df_index_state_init(index, &storage->locations);

	df_index_roots roots;
	df_index_roots_init(&roots);
	*(dd_string*)df_array_push(&roots.folders) = df_intern(folder);
	df_index_state_index_roots(index, &roots, (dd_view_string){NULL, 0});
	df_index_state_index_folders(index, &df_test_cancel, df_test_cancel_gen, true);
	df_index_state_cache_load_complete(index);
	df_index_state_scan_uncached(index, &df_test_cancel, df_test_cancel_gen);

	df_face_search* search = index->faces;
	df_test_invalidate_count_begin(DF_VIEW_INVALID_FACES);
	const uint64_t started_ms = df_now_ms();
	df_face_search_configure(search, true, true, false);
	df_face_search_loaded(search);
	df_face_search_start_scan(search);
	while (!df_face_search_is_settled(search))
	{
		(void)df_async_drain(1024);
		sys_sleep_ms(5);
	}
	const uint64_t elapsed_ms = df_now_ms() - started_ms;
	const uint32_t faces_told = df_test_invalidate_count_end();

	df_expect_u32_eq(t, (uint32_t)pictures, df_face_search_progress(search).done, "every picture is read", __FILE__,
	                 __LINE__);
	const uint32_t most = (uint32_t)(elapsed_ms / 250u) + 16u;
	df_expect_bool_eq(t, true, faces_told <= most,
	                  "the window is told a few times a second, not as each picture is read", __FILE__, __LINE__);

	df_async_stop();
	df_index_roots_free(&roots);
	df_index_state_free(index);
	df_location_cache_free(&storage->locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

typedef struct io_gate_thread_ctx
{
	df_scan_io_gate* gate;
	uint32_t entered; /* atomic: 0 waiting, 1 entered, -1u failed, 2 release */
} io_gate_thread_ctx;

static void io_gate_index_worker(void* ctx)
{
	io_gate_thread_ctx* c = (io_gate_thread_ctx*)ctx;
	df_scan_io_permit regular;
	const bool ok = df_scan_io_gate_start_index(c->gate, false, &regular);
	sys_atomic_store_u32(&c->entered, ok ? 1u : UINT32_MAX);
	while (sys_atomic_load_u32(&c->entered) == 1u)
	{
		sys_sleep_ms(1);
	}
	if (ok)
	{
		df_scan_io_permit_release(&regular);
	}
}

static void should_overlap_face_and_file_scans_only_on_seek_free_storage(dd_test* t)
{
	df_scan_io_gate gate;
	df_scan_io_gate_init(&gate);

	{
		df_scan_io_permit index_p;
		df_scan_io_permit face_p;
		df_scan_io_permit unverified_p;
		const bool i_ok = df_scan_io_gate_start_index(&gate, true, &index_p);
		const bool f_ok = df_scan_io_gate_try_start_face(&gate, true, &face_p);
		df_expect_bool_eq(t, true, i_ok && f_ok, "two known seek-free workloads can overlap", __FILE__, __LINE__);
		const bool u_ok = df_scan_io_gate_try_start_face(&gate, false, &unverified_p);
		df_expect_bool_eq(t, false, u_ok, "unverified face storage cannot overlap", __FILE__, __LINE__);
		if (u_ok)
		{
			df_scan_io_permit_release(&unverified_p);
		}
		if (f_ok)
		{
			df_scan_io_permit_release(&face_p);
		}
		if (i_ok)
		{
			df_scan_io_permit_release(&index_p);
		}
	}

	df_scan_io_permit face;
	df_expect_bool_eq(t, true, df_scan_io_gate_try_start_face(&gate, true, &face),
	                  "the face scan has a picture in flight", __FILE__, __LINE__);

	io_gate_thread_ctx ctx = {&gate, 0u};
	sys_thread index_thread;
	memset(&index_thread, 0, sizeof index_thread);
	DD_EXPECT_OK(t, sys_thread_start(&index_thread, io_gate_index_worker, &ctx, NULL));

	const uint64_t deadline = sys_monotonic_ns() + UINT64_C(5000000000);
	bool blocked = false;
	while (sys_monotonic_ns() < deadline)
	{
		df_scan_io_permit probe;
		if (!df_scan_io_gate_try_start_face(&gate, true, &probe))
		{
			blocked = true;
			break;
		}
		df_scan_io_permit_release(&probe);
		sys_thread_yield();
	}
	const bool started_too_soon = sys_atomic_load_u32(&ctx.entered) != 0u;
	df_scan_io_permit_release(&face);
	while (sys_atomic_load_u32(&ctx.entered) == 0u)
	{
		sys_sleep_ms(1);
	}
	df_scan_io_permit exclusive_probe;
	const bool probe_ok = df_scan_io_gate_try_start_face(&gate, true, &exclusive_probe);
	const bool was_exclusive = sys_atomic_load_u32(&ctx.entered) == 1u && !probe_ok;
	if (probe_ok)
	{
		df_scan_io_permit_release(&exclusive_probe);
	}
	sys_atomic_store_u32(&ctx.entered, 2u);
	sys_thread_join(&index_thread);

	df_expect_bool_eq(t, true, blocked && !started_too_soon,
	                  "the regular index waits for current work and blocks new face reads", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, was_exclusive, "the slow regular index has the disk to itself", __FILE__, __LINE__);

	df_scan_io_permit resumed;
	const bool resumed_ok = df_scan_io_gate_try_start_face(&gate, false, &resumed);
	df_expect_bool_eq(t, true, resumed_ok, "face reads resume when the regular index releases", __FILE__, __LINE__);
	if (resumed_ok)
	{
		df_scan_io_permit_release(&resumed);
	}

	df_scan_io_gate_free(&gate);
}

/* ---- Face book & database helpers ---------------------------------------------------------------------------- */

static bool edit_faces_single(df_face_book* book, const df_face_ref* refs, size_t ref_count, df_face_action action,
                              uint32_t person, df_placed_faces* out_placed)
{
	df_placement_batch batch;
	batch.person = person;
	batch.name = df_string_empty();
	df_array_init(&batch.faces, sizeof(df_face_ref));
	if (ref_count > 0)
	{
		(void)df_array_append(&batch.faces, dd_view_u8_make((const uint8_t*)refs, ref_count * sizeof(df_face_ref)));
	}
	const df_placement_batch_view view = {&batch, 1};
	df_placed_faces local;
	df_placed_faces* target = out_placed != NULL ? out_placed : &local;
	df_placed_faces_init(target);
	const bool ok = df_face_book_place(book, view, action, df_face_book_generation(book), target);
	if (out_placed == NULL)
	{
		df_placed_faces_free(&local);
	}
	df_array_free(&batch.faces);
	return ok;
}

static df_face_signature test_signature(int32_t axis)
{
	const df_faces_vector v = axis_vector(axis, 0.05f, 7);
	df_face_signature s;
	s.model = 0xfedc1234u;
	s.hash = df_faces_quantize(&v);
	return s;
}

static dd_string legacy_face_header(int32_t version, dd_slice_u8 out)
{
	const int n = snprintf((char*)out.p, out.len,
	                       "Diffractor faces,%d,,,,,,,,,,\r\n"
	                       "type,person,name,file,x,y,width,height,position,confirmed,hidden,rejected\r\n",
	                       version);
	if (n <= 0 || (size_t)n >= out.len)
	{
		return df_string_empty();
	}
	return dd_string_make(out.p, (size_t)n);
}

static bool rejected_eq_1(const df_array* rejected, uint32_t a)
{
	return rejected->count == 1 && *(const uint32_t*)df_array_at(rejected, 0) == a;
}

static bool rejected_eq_2(const df_array* rejected, uint32_t a, uint32_t b)
{
	return rejected->count == 2 && *(const uint32_t*)df_array_at(rejected, 0) == a &&
	       *(const uint32_t*)df_array_at(rejected, 1) == b;
}

static bool rejected_eq_3(const df_array* rejected, uint32_t a, uint32_t b, uint32_t c)
{
	return rejected->count == 3 && *(const uint32_t*)df_array_at(rejected, 0) == a &&
	       *(const uint32_t*)df_array_at(rejected, 1) == b && *(const uint32_t*)df_array_at(rejected, 2) == c;
}

static bool bytes_contains(dd_string haystack, dd_string needle)
{
	if (needle.len == 0)
	{
		return true;
	}
	if (needle.len > haystack.len)
	{
		return false;
	}
	for (size_t i = 0; i + needle.len <= haystack.len; ++i)
	{
		if (memcmp(haystack.p + i, needle.p, needle.len) == 0)
		{
			return true;
		}
	}
	return false;
}

static bool bytes_ends_with(dd_string s, dd_string suffix)
{
	return s.len >= suffix.len && memcmp(s.p + s.len - suffix.len, suffix.p, suffix.len) == 0;
}

static void free_picture_marks_array(df_array* arr)
{
	for (size_t i = 0; i < arr->count; ++i)
	{
		df_picture_marks* pm = df_array_at(arr, i);
		for (size_t j = 0; j < pm->marks.count; ++j)
		{
			df_face_mark_free(df_array_at(&pm->marks, j));
		}
		df_array_free(&pm->marks);
	}
	df_array_free(arr);
}

static void free_face_marks_array(df_array* arr)
{
	for (size_t i = 0; i < arr->count; ++i)
	{
		df_face_mark_free(df_array_at(arr, i));
	}
	df_array_free(arr);
}

static void persist_to_flag_fn(void* ctx, df_book_write* write)
{
	bool* persisted = (bool*)ctx;
	*persisted = true;
	df_book_write_free(write);
}

static void persist_to_array_fn(void* ctx, df_book_write* write)
{
	df_array* written = (df_array*)ctx;
	df_book_write* dst = df_array_push(written);
	if (dst != NULL)
	{
		*dst = *write;
	}
	else
	{
		df_book_write_free(write);
	}
}

typedef struct db_persist_ctx
{
	dd_test* t;
	df_face_database* db;
	size_t writes;
	const char* msg;
} db_persist_ctx;

static void persist_to_db_fn(void* ctx, df_book_write* write)
{
	db_persist_ctx* c = (db_persist_ctx*)ctx;
	c->writes += 1;
	df_expect_bool_eq(c->t, true, df_face_database_write(c->db, write), c->msg, __FILE__, __LINE__);
	df_book_write_free(write);
}

/* ---- Tests 26..37 -------------------------------------------------------------------------------------------- */

static void should_round_trip_the_face_book_as_csv(dd_test* t)
{
	uint8_t folder_buf[DF_PATH_CAP];
	const dd_string folder = df_test_temps_next_folder(df_cs("faces-csv"), dd_slice_of(folder_buf, sizeof folder_buf));
	const dd_string path = intern_combine_path(folder, df_cs("one, two.jpg"));
	const df_face_signature key = test_signature(7);
	const df_face_ref refs[] = {{path, {0.123456789012345, 0.2, 0.3, 0.4}, 0, true, key}};
	const df_face_ref measured_again[] = {{path, {0.123456789012346, 0.201, 0.3, 0.4}, 0, true, key}};
	const dd_string quoted_name = df_cs("Ann, \"Annie\"\r\nDoe \xc3\xa9");

	df_face_book book;
	df_face_book_init(&book);
	const uint32_t zac = df_face_book_create(&book, df_cs("Zac"));
	const uint32_t tom = df_face_book_create(&book, df_cs("Tom"));
	const uint32_t alex = df_face_book_create(&book, df_cs("Alex"));
	(void)df_face_book_create(&book, quoted_name);
	df_expect_u32_eq(t, 0u, df_face_book_create(&book, df_cs(" ")), "only named people enter the book", __FILE__,
	                 __LINE__);
	df_expect_u32_eq(t, tom, df_face_book_create(&book, df_cs(" tOm ")), "one stable identity per name", __FILE__,
	                 __LINE__);
	df_expect_bool_eq(t, false, df_face_book_rename(&book, alex, df_cs("Zac"), false), "rename refuses a collision",
	                  __FILE__, __LINE__);

	edit_faces_single(&book, refs, 1, DF_FACE_ACTION_REJECT, zac, NULL);
	edit_faces_single(&book, measured_again, 1, DF_FACE_ACTION_REJECT, tom, NULL);
	edit_faces_single(&book, refs, 1, DF_FACE_ACTION_HIDE, 0, NULL);

	df_array marks;
	df_array_init(&marks, sizeof(df_face_mark));
	DD_EXPECT_OK(t, df_face_book_marks(&book, path, &marks));
	df_expect_bool_eq(t, true, marks.count == 1 && df_face_mark_is_hidden(df_array_at(&marks, 0)),
	                  "one face found again and hidden", __FILE__, __LINE__);

	edit_faces_single(&book, refs, 1, DF_FACE_ACTION_UNHIDE, 0, NULL);
	edit_faces_single(&book, refs, 1, DF_FACE_ACTION_ASSIGN, alex, NULL);
	free_face_marks_array(&marks);
	df_array_init(&marks, sizeof(df_face_mark));
	DD_EXPECT_OK(t, df_face_book_marks(&book, path, &marks));
	if (marks.count >= 1)
	{
		const df_face_mark* m0 = df_array_at(&marks, 0);
		df_expect_bool_eq(t, true, rejected_eq_2(&m0->rejected, zac, tom) && !df_face_mark_is_hidden(m0),
		                  "showing and assigning to someone else preserve both rejections", __FILE__, __LINE__);
	}
	free_face_marks_array(&marks);

	edit_faces_single(&book, refs, 1, DF_FACE_ACTION_HIDE, 0, NULL);
	const df_face_ref legacy[] = {{intern_combine_path(folder, df_cs("private.jpg")), refs[0].box, 0, false, {0}}};
	edit_faces_single(&book, legacy, 1, DF_FACE_ACTION_HIDE, 0, NULL);

	size_t omitted = 0;
	df_array csv;
	df_array_init(&csv, sizeof(uint8_t));
	DD_EXPECT_OK(t, df_face_book_to_csv(&book, &csv, &omitted));
	const dd_string csv_str = dd_string_make(csv.p, csv.count);
	df_expect_bool_eq(t, true,
	                  omitted == 1u && !bytes_contains(csv_str, df_cs("private.jpg")) &&
	                      !bytes_contains(csv_str, df_cs("one, two.jpg")) && !bytes_contains(csv_str, df_cs("file,")),
	                  "no file locators in the backup; the unportable decision is counted and still held locally",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, bytes_contains(csv_str, df_cs("\"Ann, \"\"Annie\"\"\r\nDoe \xc3\xa9\"")),
	                  "quoted multiline UTF-8 name, even with no marked faces", __FILE__, __LINE__);

	df_face_book restored;
	df_face_book_init(&restored);
	const uint32_t local_tom = df_face_book_create(&restored, df_cs("Tom"));
	df_array bom_csv;
	df_array_init(&bom_csv, sizeof(uint8_t));
	(void)df_array_append(&bom_csv, dd_view_u8_make((const uint8_t*)"\xef\xbb\xbf", 3));
	(void)df_array_append(&bom_csv, df_array_bytes(&csv));
	const df_face_import_result result = df_face_book_import_csv(&restored, dd_string_make(bom_csv.p, bom_csv.count));
	df_array_free(&bom_csv);
	df_expect_bool_eq(t, true, result.ok && result.faces == 1 && result.people_added == 3 && result.people_joined == 1,
	                  "CSV merges by name, not by another book's IDs", __FILE__, __LINE__);
	if (!result.ok)
	{
		df_face_book_free(&restored);
		df_array_free(&csv);
		df_face_book_free(&book);
		return;
	}

	const df_roster* people = df_face_book_people(&restored);
	const uint32_t local_zac = df_roster_named(people, df_cs("Zac"))->id;
	const uint32_t local_alex = df_roster_named(people, df_cs("Alex"))->id;
	df_roster_release(people);

	df_face_mark mark;
	df_face_mark_init(&mark);
	const bool has_sig = df_face_book_signature_mark(&restored, &key, &mark);
	df_array restored_marks;
	df_array_init(&restored_marks, sizeof(df_face_mark));
	DD_EXPECT_OK(t, df_face_book_marks(&restored, path, &restored_marks));
	df_expect_bool_eq(t, true,
	                  restored_marks.count == 0 && df_face_book_mark_count(&restored) == 1 && has_sig &&
	                      df_face_mark_is_hidden(&mark) && mark.person == local_alex &&
	                      rejected_eq_2(&mark.rejected, local_tom, local_zac),
	                  "hidden, Alex, and both rejected identities survive together", __FILE__, __LINE__);
	free_face_marks_array(&restored_marks);
	df_face_mark_free(&mark);

	df_face_signature wrong = key;
	wrong.model += 1u;
	df_face_mark dummy_mark;
	df_face_mark_init(&dummy_mark);
	df_expect_bool_eq(t, false, df_face_book_signature_mark(&restored, &wrong, &dummy_mark),
	                  "the same bytes from another model do not match", __FILE__, __LINE__);
	wrong = key;
	wrong.hash.values[DF_FACES_VECTOR_SIZE - 1] ^= 1;
	df_expect_bool_eq(t, false, df_face_book_signature_mark(&restored, &wrong, &dummy_mark),
	                  "even the last byte must match", __FILE__, __LINE__);
	wrong = key;
	uint32_t scale_bits = 0;
	memcpy(&scale_bits, &key.hash.scale, sizeof scale_bits);
	scale_bits += 1u;
	memcpy(&wrong.hash.scale, &scale_bits, sizeof wrong.hash.scale);
	df_expect_bool_eq(t, false, df_face_book_signature_mark(&restored, &wrong, &dummy_mark),
	                  "the scale must match bit for bit", __FILE__, __LINE__);
	df_face_mark_free(&dummy_mark);

	df_array before_csv;
	df_array_init(&before_csv, sizeof(uint8_t));
	DD_EXPECT_OK(t, df_face_book_to_csv(&restored, &before_csv, NULL));

	df_placed_faces move;
	const bool move_ok = edit_faces_single(&restored, refs, 1, DF_FACE_ACTION_ASSIGN, local_zac, &move);
	df_array moved_marks;
	df_array_init(&moved_marks, sizeof(df_face_mark));
	DD_EXPECT_OK(t, df_face_book_marks(&restored, path, &moved_marks));
	if (df_expect_bool_eq(t, true, move_ok && moved_marks.count >= 1, "moved", __FILE__, __LINE__))
	{
		const df_face_mark* mm0 = df_array_at(&moved_marks, 0);
		df_expect_bool_eq(t, true,
		                  mm0->person == local_zac && !df_face_mark_is_hidden(mm0) &&
		                      rejected_eq_1(&mm0->rejected, local_tom),
		                  "only deliberate assignment to Zac overrides Not Zac; Not Tom remains", __FILE__, __LINE__);
	}
	free_face_marks_array(&moved_marks);

	df_array after_undo;
	df_array_init(&after_undo, sizeof(uint8_t));
	const bool undo_ok = move_ok && df_face_book_undo(&restored, &move.edit);
	DD_EXPECT_OK(t, df_face_book_to_csv(&restored, &after_undo, NULL));
	df_expect_bool_eq(t, true, undo_ok && dd_view_u8_eq(df_array_bytes(&before_csv), df_array_bytes(&after_undo)),
	                  "undo restores the previous person, visibility and both rejections", __FILE__, __LINE__);
	df_placed_faces_free(&move);

	df_array_clear(&after_undo);
	const bool reimport_ok = df_face_book_import_csv(&restored, csv_str).ok;
	DD_EXPECT_OK(t, df_face_book_to_csv(&restored, &after_undo, NULL));
	df_expect_bool_eq(t, true, reimport_ok && dd_view_u8_eq(df_array_bytes(&before_csv), df_array_bytes(&after_undo)),
	                  "importing the same backup twice is idempotent", __FILE__, __LINE__);
	df_array_free(&after_undo);
	df_array_free(&before_csv);

	const bool ren_ok = df_face_book_rename(&restored, local_tom, df_cs("Thomas"), false);
	const df_roster* r2 = df_face_book_people(&restored);
	const df_kept_person* thomas = df_roster_named(r2, df_cs("Thomas"));
	df_face_mark_init(&mark);
	const bool has_sig2 = df_face_book_signature_mark(&restored, &key, &mark);
	df_expect_bool_eq(t, true,
	                  ren_ok && thomas != NULL && thomas->id == local_tom && has_sig2 &&
	                      rejected_eq_2(&mark.rejected, local_tom, local_zac),
	                  "renaming a rejected person does not lose the evidence", __FILE__, __LINE__);
	df_face_mark_free(&mark);
	df_roster_release(r2);
	(void)df_face_book_rename(&restored, local_tom, df_cs("Tom"), false);

	edit_faces_single(&restored, refs, 1, DF_FACE_ACTION_REJECT, local_alex, NULL);
	const bool imp2_ok = df_face_book_import_csv(&restored, csv_str).ok;
	df_array_init(&moved_marks, sizeof(df_face_mark));
	DD_EXPECT_OK(t, df_face_book_marks(&restored, path, &moved_marks));
	df_expect_bool_eq(t, true,
	                  imp2_ok && moved_marks.count >= 1 &&
	                      ((const df_face_mark*)df_array_at(&moved_marks, 0))->person == 0u &&
	                      ((const df_face_mark*)df_array_at(&moved_marks, 0))->rejected.count == 3u,
	                  "an older backup cannot override a local rejection", __FILE__, __LINE__);
	free_face_marks_array(&moved_marks);

	edit_faces_single(&restored, refs, 1, DF_FACE_ACTION_ASSIGN, local_tom, NULL);
	edit_faces_single(&restored, refs, 1, DF_FACE_ACTION_HIDE, 0, NULL);
	const bool imp3_ok = df_face_book_import_csv(&restored, csv_str).ok;
	df_face_mark_init(&mark);
	const bool has_sig3 = df_face_book_signature_mark(&restored, &key, &mark);
	df_expect_bool_eq(t, true, imp3_ok && has_sig3 && mark.person == local_tom && df_face_mark_is_hidden(&mark),
	                  "import cannot replace or reject a locally confirmed person", __FILE__, __LINE__);
	df_face_mark_free(&mark);

	df_face_book_free(&restored);
	df_array_free(&csv);
	df_face_book_free(&book);
}

static void should_refuse_invalid_face_csv_without_changing_the_book(dd_test* t)
{
	df_face_book book;
	df_face_book_init(&book);
	(void)df_face_book_create(&book, df_cs("Keep me"));
	df_array before;
	df_array_init(&before, sizeof(uint8_t));
	DD_EXPECT_OK(t, df_face_book_to_csv(&book, &before, NULL));
	const uint64_t generation = df_face_book_generation(&book);
	bool persisted = false;
	df_face_book_persist_to(&book, persist_to_flag_fn, &persisted);

	uint8_t hdr_buf[256];
	const dd_string header = legacy_face_header(3, dd_slice_of(hdr_buf, sizeof hdr_buf));
	const char* person = "person,10,Alice,,,,,,,,,\r\n";
	const char* path = windows_path_semantics() ? "C:\\Photos\\one.jpg" : "/photos/one.jpg";

	char valid[512];
	(void)snprintf(valid, sizeof valid, "%.*s%s", (int)header.len, (const char*)header.p, person);

	char face_prefix[256];
	(void)snprintf(face_prefix, sizeof face_prefix, "face,,,%s,0.1,0.2,0.3,0.4,0,", path);

	const char* const bad_rows[] = {
		"person,10,Alice,,,,,,,,,\r\n",          "person,20,aLiCe,,,,,,,,,\r\n", "group,10,2,,,,,,,,,\r\n",
		"person,20,\"unterminated,,,,,,,,,\r\n", "alias,99,Former,,,,,,,,,\r\n", "alias,10,aLiCe,,,,,,,,,\r\n",
	};
	char buf[1536];
	for (size_t i = 0; i < sizeof bad_rows / sizeof bad_rows[0]; ++i)
	{
		(void)snprintf(buf, sizeof buf, "%s%s", valid, bad_rows[i]);
		const df_face_import_result res = df_face_book_import_csv(&book, df_cs(buf));
		df_expect_bool_eq(t, true, !res.ok && res.error[0] != '\0', "malformed or inconsistent CSV refused", __FILE__,
		                  __LINE__);
	}

	const char* const bad_face_tails[] = {"99,0,\r\n",    ",0,99\r\n", "10,0,10\r\n",
	                                      ",0,10 10\r\n", ",0,0\r\n",  ",2,\r\n"};
	for (size_t i = 0; i < sizeof bad_face_tails / sizeof bad_face_tails[0]; ++i)
	{
		(void)snprintf(buf, sizeof buf, "%s%s%s", valid, face_prefix, bad_face_tails[i]);
		const df_face_import_result res = df_face_book_import_csv(&book, df_cs(buf));
		df_expect_bool_eq(t, true, !res.ok && res.error[0] != '\0', "malformed face row refused", __FILE__, __LINE__);
	}

	const char* const bad_coords[] = {
		",nan,0.2,0.3,0.4,0,,0,\r\n",
		",0.1,0.2,-0.3,0.4,0,,0,\r\n",
		",0.1,0.2,0.3,0.4,256,,0,\r\n",
	};
	for (size_t i = 0; i < sizeof bad_coords / sizeof bad_coords[0]; ++i)
	{
		(void)snprintf(buf, sizeof buf, "%sface,,,%s%s", valid, path, bad_coords[i]);
		const df_face_import_result res = df_face_book_import_csv(&book, df_cs(buf));
		df_expect_bool_eq(t, true, !res.ok && res.error[0] != '\0', "invalid face coords refused", __FILE__, __LINE__);
	}

	const char versions[] = {'1', '9'};
	for (size_t i = 0; i < sizeof versions; ++i)
	{
		char unsupported[256];
		(void)snprintf(unsupported, sizeof unsupported, "%.*s", (int)header.len, (const char*)header.p);
		char* comma = strchr(unsupported, ',');
		if (comma != NULL)
		{
			comma[1] = versions[i];
		}
		const df_face_import_result res = df_face_book_import_csv(&book, df_cs(unsupported));
		df_expect_bool_eq(t, true, !res.ok && bytes_contains(df_cs(res.error), df_cs("version")),
		                  "older and newer formats explicitly refused", __FILE__, __LINE__);
	}

	df_face_book empty_book;
	df_face_book_init(&empty_book);
	df_array v4_bytes;
	df_array_init(&v4_bytes, sizeof(uint8_t));
	DD_EXPECT_OK(t, df_face_book_to_csv(&empty_book, &v4_bytes, NULL));
	df_face_book_free(&empty_book);

	char v4_prefix[512];
	(void)snprintf(v4_prefix, sizeof v4_prefix, "%.*sperson,10,Alice,,,,,,\r\n", (int)v4_bytes.count,
	               (const char*)v4_bytes.p);
	df_array_free(&v4_bytes);

	char values[2 * DF_FACES_VECTOR_SIZE + 1];
	memset(values, 'a', 2 * DF_FACES_VECTOR_SIZE);
	values[2 * DF_FACES_VECTOR_SIZE] = '\0';
	char values_plus[2 * DF_FACES_VECTOR_SIZE + 3];
	(void)snprintf(values_plus, sizeof values_plus, "%s00", values);
	char values_z[2 * DF_FACES_VECTOR_SIZE + 1];
	(void)snprintf(values_z, sizeof values_z, "%sz", values + 1);

	const struct
	{
		const char* model;
		const char* scale;
		const char* vals;
		const char* state;
	} bad_sigs[] = {
		{"0", "3f800000", values, "10,0,"},     {"4294967296", "3f800000", values, "10,0,"},
		{"5", "00000000", values, "10,0,"},     {"5", "bf800000", values, "10,0,"},
		{"5", "7fc00000", values, "10,0,"},     {"5", "7f800000", values, "10,0,"},
		{"5", "3f80000!", values, "10,0,"},     {"5", "3f800000", values_plus, "10,0,"},
		{"5", "3f800000", values + 1, "10,0,"}, {"5", "3f800000", values_z, "10,0,"},
		{"5", "3f800000", values, ",0,99"},     {"5", "3f800000", values, "10,0,10"},
	};
	for (size_t i = 0; i < sizeof bad_sigs / sizeof bad_sigs[0]; ++i)
	{
		(void)snprintf(buf, sizeof buf, "%ssignature,,,%s,%s,%s,%s\r\n", v4_prefix, bad_sigs[i].model,
		               bad_sigs[i].scale, bad_sigs[i].vals, bad_sigs[i].state);
		df_expect_bool_eq(t, false, df_face_book_import_csv(&book, df_cs(buf)).ok,
		                  "invalid signature data refused atomically", __FILE__, __LINE__);
	}

	(void)snprintf(buf, sizeof buf, "%ssignature,,,5,3f800000,%s,10,0,\r\nsignature,,,5,3f800000,%s,,1,\r\n", v4_prefix,
	               values, values);
	df_expect_bool_eq(t, false, df_face_book_import_csv(&book, df_cs(buf)).ok,
	                  "conflicting signature rows refused atomically", __FILE__, __LINE__);

	(void)snprintf(buf, sizeof buf, "%s%s10,1,\r\n", v4_prefix, face_prefix);
	df_expect_bool_eq(t, false, df_face_book_import_csv(&book, df_cs(buf)).ok,
	                  "legacy locator in v4 refused atomically", __FILE__, __LINE__);

	df_array after;
	df_array_init(&after, sizeof(uint8_t));
	DD_EXPECT_OK(t, df_face_book_to_csv(&book, &after, NULL));
	df_expect_bool_eq(t, true,
	                  !persisted && generation == df_face_book_generation(&book) &&
	                      dd_view_u8_eq(df_array_bytes(&before), df_array_bytes(&after)),
	                  "failed imports publish nothing, even after valid records", __FILE__, __LINE__);

	df_array_free(&after);
	df_array_free(&before);
	df_face_book_free(&book);
}

static bool book_kind_at(df_face_book* book, dd_string path, df_face_action* out_action)
{
	df_array marks;
	df_array_init(&marks, sizeof(df_face_mark));
	(void)df_face_book_marks(book, path, &marks);
	bool has = false;
	if (marks.count == 1)
	{
		const df_face_mark* m = df_array_at(&marks, 0);
		*out_action = df_face_mark_is_hidden(m) ? DF_FACE_ACTION_HIDE : DF_FACE_ACTION_ASSIGN;
		has = true;
	}
	free_face_marks_array(&marks);
	return has;
}

/* docs/faces.md#62-marks: the marks on a picture's faces go with it as Diffractor renames, moves and turns it, and with
   each face as an edit to its pixels moves the face: to the face found again that resembles its own. */
static void should_keep_marks_with_pictures_as_they_move_and_change(dd_test* t)
{
	const dd_string folder = df_intern(df_cs("C:\\pictures"));
	const df_rectd box = {0.1, 0.2, 0.2, 0.3};

	df_face_book book;
	df_face_book_init(&book);
	df_array written;
	df_array_init(&written, sizeof(df_book_write));
	df_face_book_persist_to(&book, persist_to_array_fn, &written);
	const uint32_t jane = df_face_book_create(&book, df_cs("Jane"));

	const dd_string pa = intern_combine_path(folder, df_cs("a.jpg"));
	const dd_string pb = intern_combine_path(folder, df_cs("b.jpg"));
	const dd_string pc = intern_combine_path(folder, df_cs("c.jpg"));
	const dd_string punmarked = intern_combine_path(folder, df_cs("unmarked.jpg"));

	/* Renamed, a picture takes its marks with it, and the database is told of both its paths. */
	const df_face_ref ref_a = {pa, box, 0, false, {0}};
	edit_faces_single(&book, &ref_a, 1, DF_FACE_ACTION_ASSIGN, jane, NULL);
	const df_file_move move_ab[] = {{pa, pb}};
	df_face_book_moved_files(&book, (df_file_move_view){move_ab, 1});
	df_array ma;
	df_array_init(&ma, sizeof(df_face_mark));
	(void)df_face_book_marks(&book, pa, &ma);
	df_face_action ka = DF_FACE_ACTION_ASSIGN;
	df_expect_bool_eq(t, true, ma.count == 0 && book_kind_at(&book, pb, &ka) && ka == DF_FACE_ACTION_ASSIGN,
	                  "a picture renamed keeps its marks", __FILE__, __LINE__);
	free_face_marks_array(&ma);
	df_expect_size_eq(t, 2, ((const df_book_write*)df_array_last(&written))->pictures.count,
	                  "the old path given up, the new one written", __FILE__, __LINE__);

	/* Moved together, two pictures that swap names keep their own; one moved onto another's path takes its place. */
	const df_face_ref ref_c = {pc, box, 0, false, {0}};
	edit_faces_single(&book, &ref_c, 1, DF_FACE_ACTION_HIDE, 0, NULL);
	const df_file_move swap_bc[] = {{pb, pc}, {pc, pb}};
	df_face_book_moved_files(&book, (df_file_move_view){swap_bc, 2});
	df_face_action kb = DF_FACE_ACTION_ASSIGN;
	df_face_action kc = DF_FACE_ACTION_ASSIGN;
	df_expect_bool_eq(t, true,
	                  book_kind_at(&book, pb, &kb) && kb == DF_FACE_ACTION_HIDE && book_kind_at(&book, pc, &kc) &&
	                      kc == DF_FACE_ACTION_ASSIGN,
	                  "two pictures that swapped names keep their own marks", __FILE__, __LINE__);
	const df_file_move replace_c[] = {{punmarked, pc}};
	df_face_book_moved_files(&book, (df_file_move_view){replace_c, 1});
	df_array mc;
	df_array_init(&mc, sizeof(df_face_mark));
	(void)df_face_book_marks(&book, pc, &mc);
	df_expect_size_eq(t, 0, mc.count, "a picture replaced loses the marks of the one it replaced", __FILE__, __LINE__);
	free_face_marks_array(&mc);

	/* A folder moved takes the marks of every picture in it, at any depth, and of none beside it. */
	const dd_string f2019 = intern_combine_path(folder, df_cs("2019"));
	const dd_string trip = intern_combine_path(f2019, df_cs("trip"));
	const dd_string pd_old = intern_combine_path(trip, df_cs("d.jpg"));
	const dd_string pd_new = intern_combine_path(windows_path_semantics() ? df_cs("D:\\archive\\2019\\trip")
	                                                                      : df_cs("/archive/2019/trip"),
	                                             df_cs("d.jpg"));
	const df_face_ref ref_d = {pd_old, box, 0, false, {0}};
	edit_faces_single(&book, &ref_d, 1, DF_FACE_ACTION_ASSIGN, jane, NULL);
	const df_folder_move move_f[] = {
		{f2019, df_intern(windows_path_semantics() ? df_cs("D:\\archive\\2019") : df_cs("/archive/2019"))}};
	df_face_book_moved_folders(&book, (df_folder_move_view){move_f, 1});
	df_array md;
	df_array_init(&md, sizeof(df_face_mark));
	(void)df_face_book_marks(&book, pd_old, &md);
	df_face_action kd = DF_FACE_ACTION_HIDE;
	df_expect_bool_eq(t, true, md.count == 0 && book_kind_at(&book, pd_new, &kd) && kd == DF_FACE_ACTION_ASSIGN,
	                  "a folder moved takes the marks of the pictures in it", __FILE__, __LINE__);
	free_face_marks_array(&md);
	df_expect_bool_eq(t, true, book_kind_at(&book, pb, &kb) && kb == DF_FACE_ACTION_HIDE, "and leaves those beside it",
	                  __FILE__, __LINE__);

	/* Turned by its declared orientation alone, a picture's marks turn with it, as its face record does. */
	df_face_book_turned(&book, pb, DD_ORIENTATION_TOP_LEFT, DD_ORIENTATION_RIGHT_TOP);
	df_array mb;
	df_array_init(&mb, sizeof(df_face_mark));
	(void)df_face_book_marks(&book, pb, &mb);
	if (df_expect_size_eq(t, 1, mb.count, "turned mark present", __FILE__, __LINE__))
	{
		expect_same_area(t, (df_rectd){0.5, 0.1, 0.3, 0.2}, ((const df_face_mark*)df_array_at(&mb, 0))->box,
		                 "a mark turned with its picture", 1e-6, __FILE__, __LINE__);
	}
	free_face_marks_array(&mb);

	/* Its pixels turned and cropped, a picture is read again: Jane's face is found elsewhere, resembling itself, and
	   someone else stands where the hidden face was; an unclear face nobody could compare waits where it was. */
	const dd_string edited = intern_combine_path(folder, df_cs("edited.jpg"));
	const df_rectd place_a = {0.1, 0.1, 0.2, 0.2};
	const df_rectd place_b = {0.6, 0.1, 0.2, 0.2};
	const df_rectd place_c = {0.1, 0.6, 0.2, 0.2};
	const df_rectd place_d = {0.6, 0.6, 0.2, 0.2};
	const df_rectd place_e = {0.35, 0.35, 0.1, 0.1};
	df_faces_found_face unclear;
	df_faces_found_face_init(&unclear);
	unclear.box = place_c;

	const df_faces_vector v1 = axis_vector(1, 0.02f, 1);
	const df_faces_vector v2 = axis_vector(2, 0.02f, 2);
	const df_faces_found_face before_faces[] = {
		face_like(&v1, place_a, true),
		face_like(&v2, place_b, true),
		unclear,
	};
	const df_face_ref marked[] = {{edited, place_a, 0, false, {0}}};
	const uint32_t wrong = df_face_book_create(&book, df_cs("Wren"));
	edit_faces_single(&book, marked, 1, DF_FACE_ACTION_REJECT, wrong, NULL);
	edit_faces_single(&book, marked, 1, DF_FACE_ACTION_ASSIGN, jane, NULL);
	const df_face_ref put_away[] = {
		{edited, place_b, 1, false, {0}},
		{edited, place_c, 2, false, {0}},
	};
	edit_faces_single(&book, put_away, 2, DF_FACE_ACTION_HIDE, 0, NULL);

	df_faces_found_face unclear_moved;
	df_faces_found_face_init(&unclear_moved);
	unclear_moved.box = place_e;
	const df_faces_vector v3 = axis_vector(3, 0.02f, 3);
	const df_faces_vector v4 = axis_vector(1, 0.02f, 4);
	const df_faces_found_face after_faces[] = {
		face_like(&v3, place_b, true),
		face_like(&v4, place_d, true),
		unclear_moved,
	};
	df_face_book_follow(&book, edited, (df_faces_found_face_view){before_faces, 3},
	                    (df_faces_found_face_view){after_faces, 3}, df_faces_model_id());

	df_array followed;
	df_array_init(&followed, sizeof(df_face_mark));
	(void)df_face_book_marks(&book, edited, &followed);
	const df_face_mark* fd = NULL;
	const df_face_mark* fb = NULL;
	const df_face_mark* fc = NULL;
	for (size_t i = 0; i < followed.count; ++i)
	{
		const df_face_mark* m = df_array_at(&followed, i);
		if (rectd_eq(m->box, place_d))
		{
			fd = m;
		}
		if (rectd_eq(m->box, place_b))
		{
			fb = m;
		}
		if (rectd_eq(m->box, place_c))
		{
			fc = m;
		}
	}
	df_expect_bool_eq(t, true, fd != NULL && fd->person == jane, "Jane's mark goes to her face, found elsewhere",
	                  __FILE__, __LINE__);
	df_expect_i32_eq(t, 1, fd != NULL ? fd->position : -1, "at its place in the order", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, fd != NULL && rejected_eq_1(&fd->rejected, wrong),
	                  "the face's independent rejection follows the pixels too", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, fb == NULL, "the hidden face's mark goes rather than hide someone else", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, fc != NULL, "the unclear face's mark waits where it was", __FILE__, __LINE__);
	df_expect_size_eq(t, 2, followed.count, "nothing else", __FILE__, __LINE__);
	free_face_marks_array(&followed);

	/* An edit that moved no face - colours changed - leaves every mark on its own face, however much it changed one. */
	const dd_string recoloured = intern_combine_path(folder, df_cs("recoloured.jpg"));
	const df_face_ref kept[] = {{recoloured, place_a, 0, false, {0}}};
	edit_faces_single(&book, kept, 1, DF_FACE_ACTION_ASSIGN, jane, NULL);
	const df_faces_vector v5 = axis_vector(1, 0.02f, 5);
	const df_faces_vector v6 = axis_vector(6, 0.02f, 6);
	const df_faces_found_face rec_before[] = {face_like(&v5, place_a, true)};
	const df_faces_found_face rec_after[] = {face_like(&v6, place_a, true)};
	df_face_book_follow(&book, recoloured, (df_faces_found_face_view){rec_before, 1},
	                    (df_faces_found_face_view){rec_after, 1}, df_faces_model_id());
	df_face_action kr = DF_FACE_ACTION_HIDE;
	df_expect_bool_eq(t, true, book_kind_at(&book, recoloured, &kr) && kr == DF_FACE_ACTION_ASSIGN,
	                  "a face changed in place keeps its mark", __FILE__, __LINE__);

	/* Nor does one that brings another face to light: an unclear face put away stays put away. */
	const dd_string brightened = intern_combine_path(folder, df_cs("brightened.jpg"));
	const df_face_ref hidden_unclear[] = {{brightened, place_c, 0, false, {0}}};
	edit_faces_single(&book, hidden_unclear, 1, DF_FACE_ACTION_HIDE, 0, NULL);
	const df_faces_vector v8 = axis_vector(8, 0.02f, 8);
	const df_faces_found_face bri_after[] = {unclear, face_like(&v8, place_d, true)};
	df_face_book_follow(&book, brightened, (df_faces_found_face_view){&unclear, 1},
	                    (df_faces_found_face_view){bri_after, 2}, df_faces_model_id());
	df_face_action kbr = DF_FACE_ACTION_ASSIGN;
	df_expect_bool_eq(t, true, book_kind_at(&book, brightened, &kbr) && kbr == DF_FACE_ACTION_HIDE,
	                  "an edit that finds another face leaves the marks of those in place", __FILE__, __LINE__);

	/* Turned on its side, where the detector finds no face, and back again: the mark waits, and is its face's again. */
	const dd_string sideways = intern_combine_path(folder, df_cs("sideways.jpg"));
	const df_face_ref upright_face[] = {{sideways, place_a, 0, false, {0}}};
	edit_faces_single(&book, upright_face, 1, DF_FACE_ACTION_ASSIGN, jane, NULL);
	const df_faces_vector v7 = axis_vector(1, 0.02f, 7);
	const df_faces_found_face upright[] = {face_like(&v7, place_a, true)};
	df_face_book_follow(&book, sideways, (df_faces_found_face_view){upright, 1}, (df_faces_found_face_view){NULL, 0},
	                    df_faces_model_id());
	df_face_action ks = DF_FACE_ACTION_HIDE;
	df_expect_bool_eq(t, true, book_kind_at(&book, sideways, &ks) && ks == DF_FACE_ACTION_ASSIGN,
	                  "a mark waits while its face is lost", __FILE__, __LINE__);
	df_face_book_follow(&book, sideways, (df_faces_found_face_view){NULL, 0}, (df_faces_found_face_view){upright, 1},
	                    df_faces_model_id());
	df_array ms;
	df_array_init(&ms, sizeof(df_face_mark));
	(void)df_face_book_marks(&book, sideways, &ms);
	df_expect_bool_eq(t, true,
	                  book_kind_at(&book, sideways, &ks) && ks == DF_FACE_ACTION_ASSIGN && ms.count >= 1 &&
	                      rectd_eq(((const df_face_mark*)df_array_at(&ms, 0))->box, place_a),
	                  "and is its face's again when it is found", __FILE__, __LINE__);
	free_face_marks_array(&ms);

	for (size_t i = 0; i < written.count; ++i)
	{
		df_book_write_free(df_array_at(&written, i));
	}
	df_array_free(&written);
	df_face_book_free(&book);
}

static void should_keep_the_face_book_in_its_own_database(dd_test* t)
{
	uint8_t db_buf[DF_PATH_CAP];
	uint8_t folder_buf[DF_PATH_CAP];
	const dd_string db_path = df_test_temps_next_path(df_cs(".db"), dd_slice_of(db_buf, sizeof db_buf));
	const dd_string folder = df_test_temps_next_folder(df_cs("faces-db"), dd_slice_of(folder_buf, sizeof folder_buf));
	const dd_string path = intern_combine_path(folder, df_cs("One.jpg"));
	const df_face_signature sig = test_signature(5);
	const df_face_ref refs[] = {{path, {0.25, 0.5, 0.125, 0.25}, 1, true, sig}};
	const bool ci = case_insensitive_path_identity();
	const df_face_ref variant[] = {
		{intern_combine_path(folder, df_cs("ONE.JPG")), refs[0].box, 1, ci, ci ? sig : (df_face_signature){0}}};

	df_array before;
	df_array_init(&before, sizeof(uint8_t));
	{
		df_face_database db;
		df_face_database_init(&db);
		df_expect_bool_eq(t, true, df_face_database_open(&db, db_path, DF_FACE_DB_WRITE), "the face database opens",
		                  __FILE__, __LINE__);
		df_face_book book;
		df_face_book_init(&book);
		db_persist_ctx pctx = {t, &db, 0, "write commits"};
		df_face_book_persist_to(&book, persist_to_db_fn, &pctx);
		edit_faces_single(&book, refs, 1, DF_FACE_ACTION_REJECT, df_face_book_create(&book, df_cs("Zac")), NULL);
		edit_faces_single(&book, refs, 1, DF_FACE_ACTION_REJECT, df_face_book_create(&book, df_cs("Tom")), NULL);
		edit_faces_single(&book, refs, 1, DF_FACE_ACTION_HIDE, 0, NULL);
		edit_faces_single(&book, refs, 1, DF_FACE_ACTION_UNHIDE, 0, NULL);
		edit_faces_single(&book, refs, 1, DF_FACE_ACTION_ASSIGN, df_face_book_create(&book, df_cs("Alex")), NULL);
		edit_faces_single(&book, variant, 1, DF_FACE_ACTION_HIDE, 0, NULL);
		DD_EXPECT_OK(t, df_face_book_to_csv(&book, &before, NULL));
		df_face_book_free(&book);
		df_face_database_close(&db);
	}

	df_face_database db;
	df_face_database_init(&db);
	df_expect_bool_eq(t, true, df_face_database_open(&db, db_path, DF_FACE_DB_WRITE), "the database reopens", __FILE__,
	                  __LINE__);
	df_face_book book;
	df_face_book_init(&book);
	df_expect_bool_eq(t, true, df_face_database_load(&db, &book), "the person schema loads", __FILE__, __LINE__);

	df_array after;
	df_array_init(&after, sizeof(uint8_t));
	DD_EXPECT_OK(t, df_face_book_to_csv(&book, &after, NULL));
	df_expect_bool_eq(t, true, dd_view_u8_eq(df_array_bytes(&before), df_array_bytes(&after)),
	                  "every decision including the rejected set survived on disk", __FILE__, __LINE__);
	df_array_free(&after);
	df_array_free(&before);

	df_array marks;
	df_array_init(&marks, sizeof(df_face_mark));
	DD_EXPECT_OK(t, df_face_book_marks(&book, path, &marks));
	const df_roster* roster = df_face_book_people(&book);
	const df_kept_person* alex = df_roster_named(roster, df_cs("Alex"));
	if (df_expect_size_eq(t, 1, marks.count, "one mark", __FILE__, __LINE__))
	{
		const df_face_mark* m = df_array_at(&marks, 0);
		df_expect_bool_eq(t, true,
		                  m->has_signature && df_face_signature_eq(&m->signature, &sig) && m->rejected.count == 2u &&
		                      alex != NULL && m->person == alex->id && df_face_mark_is_hidden(m) == ci,
		                  "picture identity follows the platform's path comparison", __FILE__, __LINE__);
	}
	df_roster_release(roster);
	free_face_marks_array(&marks);
	df_face_book_free(&book);
	df_face_database_close(&db);
}

static void should_backfill_face_signatures_without_choosing_between_conflicting_marks(dd_test* t)
{
	uint8_t db_buf[DF_PATH_CAP];
	uint8_t pa_buf[DF_PATH_CAP];
	uint8_t pb_buf[DF_PATH_CAP];
	const dd_string db_path = df_test_temps_next_path(df_cs(".db"), dd_slice_of(db_buf, sizeof db_buf));
	df_face_database db;
	df_face_database_init(&db);
	df_expect_bool_eq(t, true, df_face_database_open(&db, db_path, DF_FACE_DB_WRITE), "the database opens", __FILE__,
	                  __LINE__);

	df_face_book book;
	df_face_book_init(&book);
	db_persist_ctx pctx = {t, &db, 0, "the bindings and decisions commit together"};
	df_face_book_persist_to(&book, persist_to_db_fn, &pctx);

	const uint32_t ann = df_face_book_create(&book, df_cs("Ann"));
	const uint32_t tom = df_face_book_create(&book, df_cs("Tom"));
	const df_rectd box = {0.1, 0.2, 0.3, 0.4};
	const dd_string pa = df_intern(df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(pa_buf, sizeof pa_buf)));
	const dd_string pb = df_intern(df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(pb_buf, sizeof pb_buf)));
	df_face_ref a = {pa, box, 0, false, {0}};
	df_face_ref b = {pb, box, 0, false, {0}};
	edit_faces_single(&book, &a, 1, DF_FACE_ACTION_ASSIGN, ann, NULL);
	edit_faces_single(&book, &b, 1, DF_FACE_ACTION_ASSIGN, tom, NULL);
	edit_faces_single(&book, &a, 1, DF_FACE_ACTION_HIDE, 0, NULL);

	const df_face_signature key = test_signature(5);
	a.has_signature = true;
	a.signature = key;
	b.has_signature = true;
	b.signature = key;

	df_array ma;
	df_array mb;
	df_array_init(&ma, sizeof(df_face_mark));
	df_array_init(&mb, sizeof(df_face_mark));
	(void)df_face_book_marks(&book, a.path, &ma);
	(void)df_face_book_marks(&book, b.path, &mb);

	df_face_binding candidates[2];
	candidates[0].ref = a;
	df_face_mark_init(&candidates[0].was);
	(void)df_face_mark_copy(&candidates[0].was, df_array_at(&ma, 0));
	candidates[1].ref = b;
	df_face_mark_init(&candidates[1].was);
	(void)df_face_mark_copy(&candidates[1].was, df_array_at(&mb, 0));
	free_face_marks_array(&ma);
	free_face_marks_array(&mb);

	const uint64_t before = df_face_book_generation(&book);
	size_t omitted = 0;
	df_array tmp_csv;
	df_array_init(&tmp_csv, sizeof(uint8_t));
	(void)df_face_book_to_csv(&book, &tmp_csv, &omitted);
	df_array_free(&tmp_csv);

	df_face_mark sig_mark;
	df_face_mark_init(&sig_mark);
	df_expect_bool_eq(t, true,
	                  omitted == 2u &&
	                      !df_face_book_bind_signatures(&book, (df_face_binding_view){candidates, 2}, before) &&
	                      df_face_book_generation(&book) == before &&
	                      !df_face_book_signature_mark(&book, &key, &sig_mark),
	                  "two different local confirmations stay local", __FILE__, __LINE__);

	b.has_signature = false;
	edit_faces_single(&book, &b, 1, DF_FACE_ACTION_REJECT, tom, NULL);
	b.has_signature = true;
	b.signature = key;
	candidates[1].ref = b;
	df_array_init(&mb, sizeof(df_face_mark));
	(void)df_face_book_marks(&book, b.path, &mb);
	df_face_mark_free(&candidates[1].was);
	df_face_mark_init(&candidates[1].was);
	(void)df_face_mark_copy(&candidates[1].was, df_array_at(&mb, 0));
	free_face_marks_array(&mb);

	df_expect_bool_eq(t, false, df_face_book_bind_signatures(&book, (df_face_binding_view){candidates, 2}, before),
	                  "a stale migration cannot write", __FILE__, __LINE__);
	const size_t written = pctx.writes;
	df_expect_bool_eq(t, true,
	                  df_face_book_bind_signatures(&book, (df_face_binding_view){candidates, 2},
	                                               df_face_book_generation(&book)) &&
	                      pctx.writes == written + 1u,
	                  "a compatible confirmation, hide and rejection combine in one transaction", __FILE__, __LINE__);

	df_face_mark_free(&candidates[0].was);
	df_face_mark_free(&candidates[1].was);

	df_face_book disk;
	df_face_book_init(&disk);
	df_expect_bool_eq(t, true, df_face_database_load(&db, &disk), "load the backfilled book", __FILE__, __LINE__);
	const bool has_exact = df_face_book_signature_mark(&disk, &key, &sig_mark);
	df_array_init(&mb, sizeof(df_face_mark));
	(void)df_face_book_marks(&disk, b.path, &mb);
	df_expect_bool_eq(t, true,
	                  has_exact && df_face_mark_is_hidden(&sig_mark) && sig_mark.person == ann &&
	                      rejected_eq_1(&sig_mark.rejected, tom) && df_face_book_unportable_count(&disk) == 0u &&
	                      df_face_book_mark_count(&disk) == 1u && mb.count == 1u &&
	                      ((const df_face_mark*)df_array_at(&mb, 0))->has_signature &&
	                      df_face_signature_eq(&((const df_face_mark*)df_array_at(&mb, 0))->signature, &key) &&
	                      ((const df_face_mark*)df_array_at(&mb, 0))->person == ann,
	                  "both pictures link to the one complete decision after reopening", __FILE__, __LINE__);
	free_face_marks_array(&mb);
	df_face_mark_free(&sig_mark);

	df_placed_faces edit;
	const bool edit_ok = edit_faces_single(&book, &b, 1, DF_FACE_ACTION_ASSIGN, tom, &edit);
	df_array_init(&ma, sizeof(df_face_mark));
	(void)df_face_book_marks(&book, a.path, &ma);
	const bool after_edit = edit_ok && ma.count == 1u && ((const df_face_mark*)df_array_at(&ma, 0))->person == tom &&
	                        !df_face_mark_is_hidden(df_array_at(&ma, 0));
	free_face_marks_array(&ma);
	const bool undo_ok = edit_ok && df_face_book_undo(&book, &edit.edit);
	df_array_init(&ma, sizeof(df_face_mark));
	(void)df_face_book_marks(&book, a.path, &ma);
	df_expect_bool_eq(t, true,
	                  after_edit && undo_ok && ma.count == 1u &&
	                      ((const df_face_mark*)df_array_at(&ma, 0))->person == ann,
	                  "the other picture sees the current exact decision, including Undo", __FILE__, __LINE__);
	free_face_marks_array(&ma);
	df_placed_faces_free(&edit);

	DD_EXPECT(t, df_face_book_clear(&book, df_face_book_generation(&book)));
	const bool disk_loaded = df_face_database_load(&db, &disk);
	df_array all_disk;
	df_array_init(&all_disk, sizeof(df_picture_marks));
	(void)df_face_book_all_marks(&disk, &all_disk);
	df_expect_bool_eq(t, true,
	                  df_face_book_mark_count(&book) == 0u && disk_loaded && df_face_book_mark_count(&disk) == 0u &&
	                      all_disk.count == 0u,
	                  "forget clears both kinds of evidence and links", __FILE__, __LINE__);
	free_picture_marks_array(&all_disk);

	df_face_book_free(&disk);
	df_face_book_free(&book);
	df_face_database_close(&db);
}

static void should_undo_a_face_placement_as_one_book_edit(dd_test* t)
{
	uint8_t db_buf[DF_PATH_CAP];
	uint8_t p_buf[DF_PATH_CAP];
	uint8_t l_buf[DF_PATH_CAP];
	const dd_string db_path = df_test_temps_next_path(df_cs(".db"), dd_slice_of(db_buf, sizeof db_buf));
	df_face_database db;
	df_face_database_init(&db);
	df_expect_bool_eq(t, true, df_face_database_open(&db, db_path, DF_FACE_DB_WRITE), "the database opens", __FILE__,
	                  __LINE__);

	df_face_book book;
	df_face_book_init(&book);
	db_persist_ctx pctx = {t, &db, 0, "edit and inverse each commit"};
	df_face_book_persist_to(&book, persist_to_db_fn, &pctx);

	const dd_string path = df_intern(df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(p_buf, sizeof p_buf)));
	const df_face_ref left = {path, {0.1, 0.1, 0.2, 0.2}, 0, true, test_signature(1)};
	const df_face_ref right = {path, {0.6, 0.1, 0.2, 0.2}, 1, true, test_signature(2)};
	const uint32_t ann = df_face_book_create(&book, df_cs("Ann"));
	edit_faces_single(&book, &left, 1, DF_FACE_ACTION_ASSIGN, ann, NULL);
	edit_faces_single(&book, &left, 1, DF_FACE_ACTION_HIDE, 0, NULL);
	edit_faces_single(&book, &right, 1, DF_FACE_ACTION_REJECT, ann, NULL);

	df_array before;
	df_array_init(&before, sizeof(uint8_t));
	DD_EXPECT_OK(t, df_face_book_to_csv(&book, &before, NULL));

	df_placement_batch batches[2];
	batches[0].person = 0;
	batches[0].name = df_cs("Bea");
	df_array_init(&batches[0].faces, sizeof(df_face_ref));
	*(df_face_ref*)df_array_push(&batches[0].faces) = left;
	batches[1].person = ann;
	batches[1].name = df_string_empty();
	df_array_init(&batches[1].faces, sizeof(df_face_ref));
	*(df_face_ref*)df_array_push(&batches[1].faces) = right;
	const df_placement_batch_view bview = {batches, 2};

	const uint64_t started = df_face_book_generation(&book);
	const size_t written = pctx.writes;
	df_placed_faces placed;
	df_placed_faces_init(&placed);
	const bool placed_ok = df_face_book_place(&book, bview, DF_FACE_ACTION_ASSIGN, started, &placed);
	const df_roster* r1 = df_face_book_people(&book);
	df_expect_bool_eq(t, true,
	                  placed_ok && placed.people.count == 2u && df_roster_named(r1, df_cs("Bea")) != NULL &&
	                      pctx.writes == written + 1u && df_face_book_generation(&book) == started + 1u,
	                  "creating Bea, moving a hidden face, and overriding a rejection are one edit", __FILE__,
	                  __LINE__);
	df_roster_release(r1);
	if (!placed_ok)
	{
		df_placed_faces_free(&placed);
		df_array_free(&batches[0].faces);
		df_array_free(&batches[1].faces);
		df_array_free(&before);
		df_face_book_free(&book);
		df_face_database_close(&db);
		return;
	}

	const bool undo_ok = df_face_book_undo(&book, &placed.edit);
	const df_roster* r2 = df_face_book_people(&book);
	df_expect_bool_eq(t, true, undo_ok && df_roster_named(r2, df_cs("Bea")) == NULL, "undo removes the new person",
	                  __FILE__, __LINE__);
	df_roster_release(r2);

	df_face_book disk;
	df_face_book_init(&disk);
	df_array disk_csv;
	df_array book_csv;
	df_array_init(&disk_csv, sizeof(uint8_t));
	df_array_init(&book_csv, sizeof(uint8_t));
	const bool load_ok = df_face_database_load(&db, &disk);
	(void)df_face_book_to_csv(&disk, &disk_csv, NULL);
	(void)df_face_book_to_csv(&book, &book_csv, NULL);
	df_expect_bool_eq(t, true,
	                  load_ok && dd_view_u8_eq(df_array_bytes(&disk_csv), df_array_bytes(&before)) &&
	                      dd_view_u8_eq(df_array_bytes(&book_csv), df_array_bytes(&before)) &&
	                      pctx.writes == written + 2u,
	                  "undo restores all touched evidence in memory and on disk", __FILE__, __LINE__);
	df_array_free(&book_csv);
	df_array_free(&disk_csv);
	df_face_book_free(&disk);

	df_placed_faces stale;
	df_placed_faces_init(&stale);
	df_expect_bool_eq(t, false, df_face_book_place(&book, bview, DF_FACE_ACTION_ASSIGN, started, &stale),
	                  "a stale preview cannot recreate Bea", __FILE__, __LINE__);
	df_placed_faces_free(&stale);

	df_placed_faces again;
	df_placed_faces_init(&again);
	const bool again_ok = df_face_book_place(&book, bview, DF_FACE_ACTION_ASSIGN, df_face_book_generation(&book),
	                                         &again);
	df_expect_bool_eq(t, true, again_ok, "a fresh preview can move again", __FILE__, __LINE__);
	if (again_ok && again.people.count >= 1)
	{
		const df_face_ref later = {df_intern(df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(l_buf, sizeof l_buf))),
		                           left.box,
		                           0,
		                           false,
		                           {0}};
		edit_faces_single(&book, &later, 1, DF_FACE_ACTION_ASSIGN, *(const uint32_t*)df_array_at(&again.people, 0),
		                  NULL);
		df_expect_bool_eq(t, false, df_face_book_can_undo(&book, &again.edit) || df_face_book_undo(&book, &again.edit),
		                  "old inverse cannot delete a person now in use", __FILE__, __LINE__);
	}

	df_placed_faces_free(&again);
	df_placed_faces_free(&placed);
	df_array_free(&batches[0].faces);
	df_array_free(&batches[1].faces);
	df_array_free(&before);
	df_face_book_free(&book);
	df_face_database_close(&db);
}

static void should_combine_face_people_and_undo_as_one_database_edit(dd_test* t)
{
	struct
	{
		uint8_t db_buf[DF_PATH_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t p_buf[DF_PATH_CAP];
	uint8_t u_buf[DF_PATH_CAP];
	const dd_string db_path = df_test_temps_next_path(df_cs(".db"),
	                                                  dd_slice_of(storage->db_buf, sizeof storage->db_buf));
	df_face_database db;
	df_face_database_init(&db);
	df_expect_bool_eq(t, true, df_face_database_open(&db, db_path, DF_FACE_DB_WRITE), "open the book", __FILE__,
	                  __LINE__);

	df_face_book book;
	df_face_book_init(&book);
	db_persist_ctx pctx = {t, &db, 0, "the whole change commits"};
	df_face_book_persist_to(&book, persist_to_db_fn, &pctx);

	const uint32_t source = df_face_book_create(&book, df_cs("Alex S"));
	const uint32_t target = df_face_book_create(&book, df_cs("Alex Smith"));
	const uint32_t tom = df_face_book_create(&book, df_cs("Tom"));
	const uint32_t zac = df_face_book_create(&book, df_cs("Zac"));

	df_book_edit tmp_edit;
	df_book_edit_init(&tmp_edit);
	(void)df_face_book_combine(&book, df_cs("A.S."), df_cs("Alex S"), df_face_book_generation(&book), &tmp_edit);
	df_book_edit_free(&tmp_edit);
	df_book_edit_init(&tmp_edit);
	(void)df_face_book_combine(&book, df_cs("Smith"), df_cs("Alex Smith"), df_face_book_generation(&book), &tmp_edit);
	df_book_edit_free(&tmp_edit);

	const dd_string path = df_intern(df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(p_buf, sizeof p_buf)));
	const df_face_ref left = {path, {0.1, 0.1, 0.2, 0.2}, 0, true, test_signature(1)};
	const df_face_ref right = {path, {0.6, 0.1, 0.2, 0.2}, 1, true, test_signature(2)};
	const df_face_ref unknown = {df_intern(df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(u_buf, sizeof u_buf))),
	                             left.box, 0, true, test_signature(3)};
	const df_face_ref all3[] = {left, right, unknown};
	const df_face_ref right_unk[] = {right, unknown};
	const df_face_ref left_unk[] = {left, unknown};

	edit_faces_single(&book, all3, 3, DF_FACE_ACTION_REJECT, tom, NULL);
	edit_faces_single(&book, all3, 3, DF_FACE_ACTION_REJECT, zac, NULL);
	edit_faces_single(&book, right_unk, 2, DF_FACE_ACTION_REJECT, source, NULL);
	edit_faces_single(&book, left_unk, 2, DF_FACE_ACTION_REJECT, target, NULL);
	edit_faces_single(&book, &left, 1, DF_FACE_ACTION_ASSIGN, source, NULL);
	edit_faces_single(&book, &right, 1, DF_FACE_ACTION_ASSIGN, target, NULL);
	edit_faces_single(&book, left_unk, 2, DF_FACE_ACTION_HIDE, 0, NULL);

	df_array before;
	df_array_init(&before, sizeof(uint8_t));
	DD_EXPECT_OK(t, df_face_book_to_csv(&book, &before, NULL));

	const uint64_t started = df_face_book_generation(&book);
	const size_t written = pctx.writes;
	df_book_edit edit;
	df_book_edit_init(&edit);
	const bool edit_ok = df_face_book_combine(&book, df_cs("a.s."), df_cs(" smITH "), started, &edit);
	df_expect_bool_eq(t, true, edit_ok && df_face_book_generation(&book) == started + 1u && pctx.writes == written + 1u,
	                  "one change, even through two former names", __FILE__, __LINE__);
	if (!edit_ok)
	{
		df_book_edit_free(&edit);
		df_array_free(&before);
		df_face_book_free(&book);
		df_face_database_close(&db);
		dd_free(t->alloc, storage, sizeof *storage);
		return;
	}

	const df_roster* people = df_face_book_people(&book);
	df_expect_bool_eq(t, true,
	                  df_roster_person(people, source) == NULL &&
	                      df_text_ieq(df_roster_canonical_name(people, df_cs("Alex S")), df_cs("Alex Smith")) &&
	                      df_text_ieq(df_roster_canonical_name(people, df_cs(" a.s. ")), df_cs("Alex Smith")) &&
	                      df_face_book_create(&book, df_cs("Alex S")) == target &&
	                      dd_string_eq(df_roster_canonical_name(people, df_cs("Not kept")), df_cs("Not kept")),
	                  "target keeps its ID and spelling; former names resolve without another person", __FILE__,
	                  __LINE__);
	df_roster_release(people);

	df_array pair;
	df_array other;
	df_array_init(&pair, sizeof(df_face_mark));
	df_array_init(&other, sizeof(df_face_mark));
	(void)df_face_book_marks(&book, path, &pair);
	(void)df_face_book_marks(&book, unknown.path, &other);
	if (pair.count == 2u && other.count == 1u)
	{
		const df_face_mark* p0 = df_array_at(&pair, 0);
		const df_face_mark* p1 = df_array_at(&pair, 1);
		const df_face_mark* o0 = df_array_at(&other, 0);
		df_expect_bool_eq(
			t, true,
			p0->person == target && p1->person == target && df_face_mark_is_hidden(p0) && !df_face_mark_is_hidden(p1) &&
				rejected_eq_2(&p0->rejected, tom, zac) && rejected_eq_2(&p1->rejected, tom, zac) &&
				df_face_mark_is_hidden(o0) && o0->person == 0u && rejected_eq_3(&o0->rejected, target, tom, zac),
			"explicit confirmations take precedence in either direction; all other rejections and hiding stay",
			__FILE__, __LINE__);
	}
	else
	{
		df_expect_bool_eq(t, true, false, "pair/other mark counts", __FILE__, __LINE__);
	}
	free_face_marks_array(&other);
	free_face_marks_array(&pair);

	df_face_book disk;
	df_face_book_init(&disk);
	df_array disk_csv;
	df_array book_csv;
	df_array_init(&disk_csv, sizeof(uint8_t));
	df_array_init(&book_csv, sizeof(uint8_t));
	const bool reopen_ok = df_face_database_open(&db, db_path, DF_FACE_DB_WRITE) && df_face_database_load(&db, &disk);
	(void)df_face_book_to_csv(&disk, &disk_csv, NULL);
	(void)df_face_book_to_csv(&book, &book_csv, NULL);
	df_expect_bool_eq(t, true, reopen_ok && dd_view_u8_eq(df_array_bytes(&disk_csv), df_array_bytes(&book_csv)),
	                  "combined marks and aliases survive reopening", __FILE__, __LINE__);

	df_book_edit noop_edit;
	df_book_edit_init(&noop_edit);
	df_expect_bool_eq(t, false,
	                  df_face_book_combine(&book, df_cs("A.S."), df_cs("Alex Smith"), df_face_book_generation(&book),
	                                       &noop_edit),
	                  "an alias and its owner are already one person", __FILE__, __LINE__);
	df_book_edit_free(&noop_edit);

	const bool undo_ok = df_face_book_undo(&book, &edit);
	df_array_clear(&book_csv);
	df_array_clear(&disk_csv);
	(void)df_face_book_to_csv(&book, &book_csv, NULL);
	const bool disk_reload = df_face_database_load(&db, &disk);
	(void)df_face_book_to_csv(&disk, &disk_csv, NULL);
	df_expect_bool_eq(t, true,
	                  undo_ok && pctx.writes == written + 2u &&
	                      dd_view_u8_eq(df_array_bytes(&book_csv), df_array_bytes(&before)) && disk_reload &&
	                      dd_view_u8_eq(df_array_bytes(&disk_csv), df_array_bytes(&before)),
	                  "one undo restores both IDs, aliases, hidden flags and every original rejection", __FILE__,
	                  __LINE__);

	df_book_edit stale_edit;
	df_book_edit_init(&stale_edit);
	df_expect_bool_eq(t, false, df_face_book_combine(&book, df_cs("Alex S"), df_cs("Alex Smith"), started, &stale_edit),
	                  "refuse a stale preview", __FILE__, __LINE__);
	df_book_edit_free(&stale_edit);

	df_array_free(&book_csv);
	df_array_free(&disk_csv);
	df_face_book_free(&disk);
	df_book_edit_free(&edit);
	df_array_free(&before);
	df_face_book_free(&book);
	df_face_database_close(&db);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_combine_file_only_face_names(dd_test* t)
{
	df_face_book book;
	df_face_book_init(&book);
	df_array empty;
	df_array_init(&empty, sizeof(uint8_t));
	DD_EXPECT_OK(t, df_face_book_to_csv(&book, &empty, NULL));

	df_book_edit first;
	df_book_edit_init(&first);
	const bool first_ok = df_face_book_combine(&book, df_cs("A."), df_cs("Alex"), df_face_book_generation(&book),
	                                           &first);
	const df_roster* r1 = df_face_book_people(&book);
	df_expect_bool_eq(t, true,
	                  first_ok && r1->people.count == 1u &&
	                      df_text_ieq(df_roster_canonical_name(r1, df_cs("a.")), df_cs("Alex")),
	                  "two names from files materialize just the retained person", __FILE__, __LINE__);
	df_roster_release(r1);

	df_array after_undo;
	df_array_init(&after_undo, sizeof(uint8_t));
	const bool undo_ok = first_ok && df_face_book_undo(&book, &first);
	DD_EXPECT_OK(t, df_face_book_to_csv(&book, &after_undo, NULL));
	df_expect_bool_eq(t, true, undo_ok && dd_view_u8_eq(df_array_bytes(&after_undo), df_array_bytes(&empty)),
	                  "undo restores a file-only book", __FILE__, __LINE__);
	df_array_free(&after_undo);
	df_book_edit_free(&first);

	const uint32_t old = df_face_book_create(&book, df_cs("A."));
	df_book_edit next;
	df_book_edit_init(&next);
	const bool next_ok = df_face_book_combine(&book, df_cs("A."), df_cs("Alex"), df_face_book_generation(&book), &next);
	const df_roster* r2 = df_face_book_people(&book);
	const df_kept_person* named = df_roster_named(r2, df_cs("Alex"));
	df_expect_bool_eq(t, true, next_ok && named != NULL && named->id != old && df_roster_person(r2, old) == NULL,
	                  "a file-only target receives its own identity", __FILE__, __LINE__);
	const uint32_t target = named != NULL ? named->id : 0u;
	df_roster_release(r2);
	if (!next_ok || target == 0u)
	{
		df_book_edit_free(&next);
		df_array_free(&empty);
		df_face_book_free(&book);
		return;
	}

	uint8_t p_buf[DF_PATH_CAP];
	const df_face_ref ref = {df_intern(df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(p_buf, sizeof p_buf))),
	                         {0.1, 0.2, 0.3, 0.4},
	                         0,
	                         false,
	                         {0}};
	df_placement_batch assignment;
	assignment.person = 0;
	assignment.name = df_cs("a.");
	df_array_init(&assignment.faces, sizeof(df_face_ref));
	*(df_face_ref*)df_array_push(&assignment.faces) = ref;
	df_placed_faces placed;
	df_placed_faces_init(&placed);
	const bool placed_ok = df_face_book_place(&book, (df_placement_batch_view){&assignment, 1}, DF_FACE_ACTION_ASSIGN,
	                                          df_face_book_generation(&book), &placed);
	df_expect_bool_eq(t, true,
	                  placed_ok && placed.people.count == 1u &&
	                      *(const uint32_t*)df_array_at(&placed.people, 0) == target &&
	                      !df_face_book_undo(&book, &next),
	                  "assignment resolves the former name; intervening evidence expires combine undo", __FILE__,
	                  __LINE__);

	df_placed_faces_free(&placed);
	df_array_free(&assignment.faces);
	df_book_edit_free(&next);
	df_array_free(&empty);
	df_face_book_free(&book);
}

static void should_restore_combined_face_names_from_csv(dd_test* t)
{
	struct
	{
		uint8_t p2_buf[DF_PATH_CAP];
		char v2[DF_PATH_CAP + 512];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	df_face_book kept;
	df_face_book_init(&kept);
	df_book_edit ed;
	df_book_edit_init(&ed);
	(void)df_face_book_combine(&kept, df_cs("Ann, Jr."), df_cs("Anne"), df_face_book_generation(&kept), &ed);
	df_book_edit_free(&ed);
	df_book_edit_init(&ed);
	(void)df_face_book_combine(&kept, df_cs("Annie"), df_cs("Anne"), df_face_book_generation(&kept), &ed);
	df_book_edit_free(&ed);

	uint8_t p1_buf[DF_PATH_CAP];
	const df_face_signature sig = test_signature(1);
	const df_face_ref confirmed = {df_intern(
									   df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(p1_buf, sizeof p1_buf))),
	                               {0.1, 0.2, 0.3, 0.4},
	                               0,
	                               true,
	                               sig};
	edit_faces_single(&kept, &confirmed, 1, DF_FACE_ACTION_ASSIGN, df_face_book_create(&kept, df_cs("Annie")), NULL);
	edit_faces_single(&kept, &confirmed, 1, DF_FACE_ACTION_HIDE, 0, NULL);

	df_array csv;
	df_array_init(&csv, sizeof(uint8_t));
	DD_EXPECT_OK(t, df_face_book_to_csv(&kept, &csv, NULL));
	const dd_string csv_str = dd_string_make(csv.p, csv.count);

	df_face_book fresh;
	df_face_book_init(&fresh);
	df_array fresh_csv;
	df_array_init(&fresh_csv, sizeof(uint8_t));
	const bool fresh_ok = df_face_book_import_csv(&fresh, csv_str).ok;
	(void)df_face_book_to_csv(&fresh, &fresh_csv, NULL);
	df_expect_bool_eq(t, true, fresh_ok && dd_view_u8_eq(df_array_bytes(&fresh_csv), df_array_bytes(&csv)),
	                  "combined file names round trip", __FILE__, __LINE__);
	df_array_free(&fresh_csv);
	df_face_book_free(&fresh);

	df_face_book local;
	df_face_book_init(&local);
	(void)df_face_book_create(&local, df_cs("Unrelated"));
	const uint32_t existing = df_face_book_create(&local, df_cs("Ann, Jr."));
	const df_face_import_result merged = df_face_book_import_csv(&local, csv_str);
	const uint64_t after = df_face_book_generation(&local);
	df_face_mark joined;
	df_face_mark_init(&joined);
	const bool has_joined = df_face_book_signature_mark(&local, &sig, &joined);
	const df_roster* lr = df_face_book_people(&local);
	df_expect_bool_eq(t, true,
	                  merged.ok && merged.people_joined == 1u && merged.people_added == 0u && has_joined &&
	                      joined.person == existing && df_face_mark_is_hidden(&joined) &&
	                      df_face_book_create(&local, df_cs("Anne")) == existing &&
	                      df_text_ieq(df_roster_canonical_name(lr, df_cs("Annie")), df_cs("Ann, Jr.")) &&
	                      df_face_book_import_csv(&local, csv_str).ok && df_face_book_generation(&local) == after,
	                  "join even by an imported former name, keeping local ID and spelling; reimport is a no-op",
	                  __FILE__, __LINE__);
	df_roster_release(lr);
	df_face_mark_free(&joined);

	/* In a v2 backup all three names had separate IDs. Two rejections now name one person; the confirmation
	   conflicts only after remapping, even though this picture is new to the local profile. */
	const dd_string path = df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(storage->p2_buf, sizeof storage->p2_buf));
	uint8_t hdr_buf[256];
	const dd_string v2_hdr = legacy_face_header(2, dd_slice_of(hdr_buf, sizeof hdr_buf));
	(void)snprintf(storage->v2, sizeof storage->v2,
	               "%.*s"
	               "person,1,\"Ann, Jr.\",,,,,,,,,\r\nperson,2,Anne,,,,,,,,,\r\n"
	               "person,3,Annie,,,,,,,,,\r\nperson,4,Zac,,,,,,,,,\r\n"
	               "face,,,\"%.*s\",0.1,0.2,0.3,0.4,0,1,1,2 3 4\r\n",
	               (int)v2_hdr.len, (const char*)v2_hdr.p, (int)path.len, (const char*)path.p);
	const df_face_import_result imported = df_face_book_import_csv(&local, df_cs(storage->v2));
	df_array marks;
	df_array_init(&marks, sizeof(df_face_mark));
	(void)df_face_book_marks(&local, path, &marks);
	const df_roster* lr2 = df_face_book_people(&local);
	const df_kept_person* local_zac = df_roster_named(lr2, df_cs("Zac"));
	df_expect_bool_eq(t, true,
	                  imported.ok && local_zac != NULL && marks.count == 1u &&
	                      df_face_mark_is_hidden(df_array_at(&marks, 0)) &&
	                      ((const df_face_mark*)df_array_at(&marks, 0))->person == 0u &&
	                      rejected_eq_2(&((const df_face_mark*)df_array_at(&marks, 0))->rejected, existing,
	                                    local_zac->id),
	                  "older backups resolve aliases and preserve the union of rejections", __FILE__, __LINE__);
	df_roster_release(lr2);
	free_face_marks_array(&marks);
	df_face_book_free(&local);

	df_face_book ambiguous;
	df_face_book_init(&ambiguous);
	(void)df_face_book_create(&ambiguous, df_cs("Anne"));
	(void)df_face_book_create(&ambiguous, df_cs("Annie"));
	df_array before;
	df_array_init(&before, sizeof(uint8_t));
	DD_EXPECT_OK(t, df_face_book_to_csv(&ambiguous, &before, NULL));
	const uint64_t generation = df_face_book_generation(&ambiguous);
	df_array after_csv;
	df_array_init(&after_csv, sizeof(uint8_t));
	const bool amb_ok = df_face_book_import_csv(&ambiguous, csv_str).ok;
	(void)df_face_book_to_csv(&ambiguous, &after_csv, NULL);
	df_expect_bool_eq(t, true,
	                  !amb_ok && dd_view_u8_eq(df_array_bytes(&after_csv), df_array_bytes(&before)) &&
	                      df_face_book_generation(&ambiguous) == generation,
	                  "an import cannot silently combine two different existing people", __FILE__, __LINE__);
	df_array_free(&after_csv);
	df_array_free(&before);
	df_face_book_free(&ambiguous);

	df_array_free(&csv);
	df_face_book_free(&kept);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_migrate_an_older_face_database_without_losing_evidence(dd_test* t)
{
	sqlite3_initialize();
	const int32_t versions[] = {2, 3};
	for (size_t vi = 0; vi < sizeof versions / sizeof versions[0]; ++vi)
	{
		const int32_t version = versions[vi];
		uint8_t db_buf[DF_PATH_CAP];
		const dd_string path = df_test_temps_next_path(df_cs(".db"), dd_slice_of(db_buf, sizeof db_buf));
		sqlite3* raw = NULL;
		df_expect_i32_eq(t, SQLITE_OK, sqlite3_open((const char*)path.p, &raw), "create original schema", __FILE__,
		                 __LINE__);
		const char* folder = windows_path_semantics() ? "C:\\Photos" : "/photos";
		char fixture[1024];
		(void)
			snprintf(fixture, sizeof fixture,
		             "CREATE TABLE face_people (id INTEGER PRIMARY KEY CHECK(id BETWEEN 1 AND 4294967295), "
		             "name TEXT NOT NULL CHECK(length(name) > 0));"
		             "CREATE TABLE face_marks (id INTEGER PRIMARY KEY, folder TEXT NOT NULL, name TEXT NOT NULL, "
		             "x REAL NOT NULL, y REAL NOT NULL, w REAL NOT NULL, h REAL NOT NULL, position INTEGER NOT NULL, "
		             "person INTEGER REFERENCES face_people(id), hidden INTEGER NOT NULL CHECK(hidden IN (0,1)));"
		             "CREATE TABLE face_rejections (mark INTEGER NOT NULL REFERENCES face_marks(id) ON DELETE CASCADE, "
		             "person INTEGER NOT NULL REFERENCES face_people(id), PRIMARY KEY(mark,person)) WITHOUT ROWID;"
		             "INSERT INTO face_people VALUES (7,'Ann'),(15,'Zac'),(27,'Tom');"
		             "INSERT INTO face_marks VALUES(5,'%s','one.jpg',0.1,0.2,0.3,0.4,2,7,1);"
		             "INSERT INTO face_rejections VALUES(5,15),(5,27); PRAGMA user_version=%d;",
		             folder, version);
		df_expect_i32_eq(t, SQLITE_OK, sqlite3_exec(raw, fixture, NULL, NULL, NULL), "populated older book", __FILE__,
		                 __LINE__);
		if (version == 3)
		{
			df_expect_i32_eq(
				t, SQLITE_OK,
				sqlite3_exec(raw,
			                 "CREATE TABLE face_aliases (name TEXT PRIMARY KEY CHECK(length(name) > 0), "
			                 "person INTEGER NOT NULL REFERENCES face_people(id) ON DELETE CASCADE) WITHOUT ROWID; "
			                 "INSERT INTO face_aliases VALUES ('A.',7)",
			                 NULL, NULL, NULL),
				"original former name", __FILE__, __LINE__);
		}
		sqlite3_close(raw);

		df_face_database db;
		df_face_database_init(&db);
		df_face_book book;
		df_face_book_init(&book);
		df_expect_bool_eq(t, true,
		                  df_face_database_open(&db, path, DF_FACE_DB_WRITE) && df_face_database_load(&db, &book),
		                  "open and migrate without replacing existing tables", __FILE__, __LINE__);

		const dd_string pic = intern_combine_path(df_cs(folder), df_cs("one.jpg"));
		df_array marks;
		df_array_init(&marks, sizeof(df_face_mark));
		(void)df_face_book_marks(&book, pic, &marks);
		const df_roster* roster = df_face_book_people(&book);
		const bool alias_ok = version == 2 || df_text_ieq(df_roster_canonical_name(roster, df_cs("A.")), df_cs("Ann"));
		df_expect_bool_eq(t, true,
		                  roster->people.count == 3u && marks.count == 1u &&
		                      ((const df_face_mark*)df_array_at(&marks, 0))->person == 7u &&
		                      df_face_mark_is_hidden(df_array_at(&marks, 0)) &&
		                      ((const df_face_mark*)df_array_at(&marks, 0))->position == 2 &&
		                      rejected_eq_2(&((const df_face_mark*)df_array_at(&marks, 0))->rejected, 15u, 27u) &&
		                      df_face_book_unportable_count(&book) == 1u && alias_ok,
		                  "the migration preserves the user's original IDs, positive and negative evidence", __FILE__,
		                  __LINE__);
		df_roster_release(roster);
		free_face_marks_array(&marks);

		db_persist_ctx pctx = {t, &db, 0, "write to migrated book"};
		df_face_book_persist_to(&book, persist_to_db_fn, &pctx);
		df_book_edit edit;
		df_book_edit_init(&edit);
		const bool edit_ok = df_face_book_combine(&book, df_cs("Annie"), df_cs("Ann"), df_face_book_generation(&book),
		                                          &edit);
		df_face_book disk;
		df_face_book_init(&disk);
		df_array disk_csv;
		df_array book_csv;
		df_array_init(&disk_csv, sizeof(uint8_t));
		df_array_init(&book_csv, sizeof(uint8_t));
		const bool reopen_ok = df_face_database_open(&db, path, DF_FACE_DB_WRITE) && df_face_database_load(&db, &disk);
		(void)df_face_book_to_csv(&disk, &disk_csv, NULL);
		(void)df_face_book_to_csv(&book, &book_csv, NULL);
		df_expect_bool_eq(t, true,
		                  edit_ok && reopen_ok && dd_view_u8_eq(df_array_bytes(&disk_csv), df_array_bytes(&book_csv)),
		                  "migrated book can persist a former name and reopen", __FILE__, __LINE__);

		df_array_free(&book_csv);
		df_array_free(&disk_csv);
		df_face_book_free(&disk);
		df_book_edit_free(&edit);
		df_face_book_free(&book);
		df_face_database_close(&db);
	}
}

static int32_t sqlite_exec_path(dd_string path, const char* sql)
{
	sqlite3* raw = NULL;
	int32_t result = sqlite3_open((const char*)path.p, &raw);
	if (result == SQLITE_OK)
	{
		result = sqlite3_exec(raw, sql, NULL, NULL, NULL);
	}
	sqlite3_close(raw);
	return result;
}

static dd_string sqlite_query_text(dd_string path, const char* sql, dd_slice_u8 out)
{
	sqlite3* raw = NULL;
	sqlite3_stmt* read = NULL;
	dd_string answer = df_string_empty();
	if (sqlite3_open((const char*)path.p, &raw) == SQLITE_OK &&
	    sqlite3_prepare_v2(raw, sql, -1, &read, NULL) == SQLITE_OK && sqlite3_step(read) == SQLITE_ROW)
	{
		const uint8_t* text = (const uint8_t*)sqlite3_column_text(read, 0);
		if (text != NULL)
		{
			answer = df_text_copy(out, dd_string_cstr((const char*)text));
		}
	}
	sqlite3_finalize(read);
	sqlite3_close(raw);
	return answer;
}

/* docs/faces.md#64-the-face-database: a version 4 book, as the release before not a face wrote it, opens as version 5
   with every name, mark and decision it held, and can then say a face is not a face - written by the connection that
   widened it and read back by another - while its check still refuses anything else. A window that only reads opens no
   version 4 book, and leaves it as it was. */
static void should_keep_every_mark_of_a_version_4_face_database_and_let_it_mark_not_faces(dd_test* t)
{
	struct
	{
		uint8_t q_buf[DF_MESSAGE_CAP];
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	/* SQLite is built to be initialized before its first use, which a test run alone may not have made yet. */
	sqlite3_initialize();
	uint8_t db_buf[DF_PATH_CAP];
	uint8_t extra_buf[DF_PATH_CAP];
	const dd_string path = df_test_temps_next_path(df_cs(".db"), dd_slice_of(db_buf, sizeof db_buf));
	const char* folder = windows_path_semantics() ? "C:\\Photos" : "/photos";
	const dd_string picture = intern_combine_path(df_cs(folder), df_cs("one.jpg"));
	const df_face_signature key = test_signature(9);

	char fixture[2048];
	(void)snprintf(
		fixture, sizeof fixture,
		"CREATE TABLE face_people (id INTEGER PRIMARY KEY CHECK(id BETWEEN 1 AND 4294967295), "
		"name TEXT NOT NULL CHECK(length(name) > 0));"
		"CREATE TABLE face_marks (id INTEGER PRIMARY KEY, folder TEXT NOT NULL, name TEXT NOT NULL, "
		"x REAL NOT NULL, y REAL NOT NULL, w REAL NOT NULL, h REAL NOT NULL, position INTEGER NOT NULL, "
		"person INTEGER REFERENCES face_people(id), hidden INTEGER NOT NULL CHECK(hidden IN (0,1)));"
		"CREATE TABLE face_rejections (mark INTEGER NOT NULL REFERENCES face_marks(id) ON DELETE CASCADE, "
		"person INTEGER NOT NULL REFERENCES face_people(id), PRIMARY KEY(mark,person)) WITHOUT ROWID;"
		"CREATE INDEX face_marks_exact ON face_marks(folder,name);"
		"CREATE INDEX face_marks_place ON face_marks(folder COLLATE NOCASE,name COLLATE NOCASE);"
		"CREATE TABLE face_aliases (name TEXT PRIMARY KEY CHECK(length(name) > 0), "
		"person INTEGER NOT NULL REFERENCES face_people(id) ON DELETE CASCADE) WITHOUT ROWID;"
		"CREATE TABLE face_signatures (id INTEGER PRIMARY KEY, key BLOB NOT NULL UNIQUE, "
		"person INTEGER REFERENCES face_people(id), hidden INTEGER NOT NULL CHECK(hidden IN (0,1)));"
		"CREATE TABLE face_signature_rejections (signature INTEGER NOT NULL REFERENCES face_signatures(id) ON DELETE "
		"CASCADE, person INTEGER NOT NULL REFERENCES face_people(id), PRIMARY KEY(signature,person)) WITHOUT ROWID;"
		"CREATE TABLE face_mark_signatures (mark INTEGER PRIMARY KEY REFERENCES face_marks(id) ON DELETE CASCADE, "
		"signature INTEGER NOT NULL REFERENCES face_signatures(id) DEFERRABLE INITIALLY DEFERRED);"
		"INSERT INTO face_people VALUES (7,'Ann'),(15,'Zac');"
		"INSERT INTO face_aliases VALUES ('A.',7);"
		"INSERT INTO face_marks VALUES (5,'%s','one.jpg',0.1,0.2,0.3,0.4,2,7,1);"
		"INSERT INTO face_rejections VALUES (5,15);"
		"PRAGMA user_version=4;",
		folder);
	{
		sqlite3* raw = NULL;
		df_expect_i32_eq(t, SQLITE_OK, sqlite3_open((const char*)path.p, &raw), "create a version 4 book", __FILE__,
		                 __LINE__);
		df_expect_i32_eq(t, SQLITE_OK, sqlite3_exec(raw, fixture, NULL, NULL, NULL), "with what it held", __FILE__,
		                 __LINE__);

		uint8_t blob[8 + DF_FACES_VECTOR_SIZE];
		uint32_t scale = 0;
		memcpy(&scale, &key.hash.scale, sizeof scale);
		for (size_t i = 0; i < 4; ++i)
		{
			blob[i] = (uint8_t)(key.model >> (8u * i));
			blob[4 + i] = (uint8_t)(scale >> (8u * i));
		}
		memcpy(blob + 8, key.hash.values, DF_FACES_VECTOR_SIZE);
		sqlite3_stmt* put = NULL;
		df_expect_i32_eq(t, SQLITE_OK,
		                 sqlite3_prepare_v2(raw, "INSERT INTO face_signatures VALUES (1, ?, NULL, 1)", -1, &put, NULL),
		                 "a hidden decision by signature", __FILE__, __LINE__);
		sqlite3_bind_blob(put, 1, blob, (int)sizeof blob, SQLITE_TRANSIENT);
		df_expect_i32_eq(t, SQLITE_DONE, sqlite3_step(put), "is kept", __FILE__, __LINE__);
		sqlite3_finalize(put);
		df_expect_i32_eq(t, SQLITE_OK,
		                 sqlite3_exec(raw, "INSERT INTO face_signature_rejections VALUES (1,7)", NULL, NULL, NULL),
		                 "ruling out Ann", __FILE__, __LINE__);
		sqlite3_close(raw);
	}

	df_face_database reader;
	df_face_database_init(&reader);
	df_expect_bool_eq(t, true,
	                  !df_face_database_open(&reader, path, DF_FACE_DB_READ) &&
	                      dd_string_eq(sqlite_query_text(path, "PRAGMA user_version",
	                                                     dd_slice_of(storage->q_buf, sizeof storage->q_buf)),
	                                   df_cs("4")),
	                  "a window that only reads opens no version 4 book, and leaves it as it was", __FILE__, __LINE__);
	df_face_database_close(&reader);

	df_face_database db;
	df_face_database_init(&db);
	df_face_book book;
	df_face_book_init(&book);
	df_expect_bool_eq(t, true, df_face_database_open(&db, path, DF_FACE_DB_WRITE) && df_face_database_load(&db, &book),
	                  "the window writing the book opens it", __FILE__, __LINE__);

	df_array marks;
	df_array_init(&marks, sizeof(df_face_mark));
	(void)df_face_book_marks(&book, picture, &marks);
	df_face_mark decision;
	df_face_mark_init(&decision);
	const bool has_dec = df_face_book_signature_mark(&book, &key, &decision);
	const df_roster* roster = df_face_book_people(&book);
	df_expect_bool_eq(t, true,
	                  roster->people.count == 2u &&
	                      df_text_ieq(df_roster_canonical_name(roster, df_cs("A.")), df_cs("Ann")) &&
	                      marks.count == 1u && ((const df_face_mark*)df_array_at(&marks, 0))->person == 7u &&
	                      ((const df_face_mark*)df_array_at(&marks, 0))->visibility == DF_FACE_VISIBILITY_HIDDEN &&
	                      ((const df_face_mark*)df_array_at(&marks, 0))->position == 2 &&
	                      rejected_eq_1(&((const df_face_mark*)df_array_at(&marks, 0))->rejected, 15u) && has_dec &&
	                      decision.visibility == DF_FACE_VISIBILITY_HIDDEN && rejected_eq_1(&decision.rejected, 7u),
	                  "with every name, mark and decision it held", __FILE__, __LINE__);
	df_roster_release(roster);
	df_face_mark_free(&decision);
	free_face_marks_array(&marks);

	const bool v5_ok = dd_string_eq(sqlite_query_text(path, "PRAGMA user_version",
	                                                  dd_slice_of(storage->q_buf, sizeof storage->q_buf)),
	                                df_cs("5")) &&
	                   bytes_ends_with(sqlite_query_text(path,
	                                                     "SELECT sql FROM sqlite_master WHERE name = 'face_marks'",
	                                                     dd_slice_of(storage->q_buf, sizeof storage->q_buf)),
	                                   df_cs("CHECK(hidden IN (0,1,2)))")) &&
	                   bytes_ends_with(sqlite_query_text(path,
	                                                     "SELECT sql FROM sqlite_master WHERE name = 'face_signatures'",
	                                                     dd_slice_of(storage->q_buf, sizeof storage->q_buf)),
	                                   df_cs("CHECK(hidden IN (0,1,2)))")) &&
	                   dd_string_eq(sqlite_query_text(path, "PRAGMA integrity_check",
	                                                  dd_slice_of(storage->q_buf, sizeof storage->q_buf)),
	                                df_cs("ok"));
	df_expect_bool_eq(t, true, v5_ok, "as version 5, whose marks can say a face is not a face", __FILE__, __LINE__);

	db_persist_ctx pctx = {t, &db, 0, "not a face is written"};
	df_face_book_persist_to(&book, persist_to_db_fn, &pctx);
	const df_face_ref ref1 = {picture, {0.1, 0.2, 0.3, 0.4}, 2, false, {0}};
	const df_face_ref ref2 = {df_intern(
								  df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(extra_buf, sizeof extra_buf))),
	                          {0.1, 0.1, 0.2, 0.2},
	                          0,
	                          true,
	                          key};
	edit_faces_single(&book, &ref1, 1, DF_FACE_ACTION_NOT_A_FACE, 0, NULL);
	edit_faces_single(&book, &ref2, 1, DF_FACE_ACTION_NOT_A_FACE, 0, NULL);

	df_face_database again;
	df_face_database_init(&again);
	df_face_book disk;
	df_face_book_init(&disk);
	const bool again_ok = df_face_database_open(&again, path, DF_FACE_DB_READ) && df_face_database_load(&again, &disk);
	df_array disk_marks;
	df_array_init(&disk_marks, sizeof(df_face_mark));
	(void)df_face_book_marks(&disk, picture, &disk_marks);
	df_face_mark disk_sig;
	df_face_mark_init(&disk_sig);
	const bool has_disk_sig = df_face_book_signature_mark(&disk, &key, &disk_sig);
	df_expect_bool_eq(t, true,
	                  again_ok && disk_marks.count > 0 &&
	                      ((const df_face_mark*)df_array_at(&disk_marks, 0))->visibility ==
	                          DF_FACE_VISIBILITY_NOT_A_FACE &&
	                      has_disk_sig && disk_sig.visibility == DF_FACE_VISIBILITY_NOT_A_FACE,
	                  "by the window that widened it, and read back by another", __FILE__, __LINE__);
	df_face_mark_free(&disk_sig);
	free_face_marks_array(&disk_marks);

	df_expect_bool_eq(t, true,
	                  sqlite_exec_path(path, "UPDATE face_marks SET hidden = 3") == SQLITE_CONSTRAINT &&
	                      sqlite_exec_path(path, "UPDATE face_signatures SET hidden = 3") == SQLITE_CONSTRAINT,
	                  "while anything else is still refused", __FILE__, __LINE__);

	df_face_book_free(&disk);
	df_face_database_close(&again);
	df_face_book_free(&book);
	df_face_database_close(&db);
	dd_free(t->alloc, storage, sizeof *storage);
}

static void should_refuse_an_incompatible_face_database(dd_test* t)
{
	sqlite3_initialize();
	const int32_t versions[] = {0, 1, 2, 3, 4, 99};
	for (size_t i = 0; i < sizeof versions / sizeof versions[0]; ++i)
	{
		const int32_t version = versions[i];
		uint8_t db_buf[DF_PATH_CAP];
		const dd_string path = df_test_temps_next_path(df_cs(".db"), dd_slice_of(db_buf, sizeof db_buf));
		sqlite3* raw = NULL;
		df_expect_i32_eq(t, SQLITE_OK, sqlite3_open((const char*)path.p, &raw), "create fixture", __FILE__, __LINE__);
		char sql[256];
		(void)snprintf(sql, sizeof sql,
		               "CREATE TABLE face_groups(id INTEGER PRIMARY KEY); "
		               "INSERT INTO face_groups VALUES (42); PRAGMA user_version=%d",
		               version);
		df_expect_i32_eq(t, SQLITE_OK, sqlite3_exec(raw, sql, NULL, NULL, NULL), "incompatible schema", __FILE__,
		                 __LINE__);
		sqlite3_close(raw);

		df_face_database db;
		df_face_database_init(&db);
		df_expect_bool_eq(t, false, df_face_database_open(&db, path, DF_FACE_DB_WRITE) || df_face_database_is_open(&db),
		                  "an incompatible file is not opened for writing", __FILE__, __LINE__);
		df_face_database_close(&db);

		df_expect_i32_eq(t, SQLITE_OK, sqlite3_open((const char*)path.p, &raw), "read untouched fixture", __FILE__,
		                 __LINE__);
		sqlite3_stmt* read = NULL;
		df_expect_i32_eq(t, SQLITE_OK,
		                 sqlite3_prepare_v2(raw,
		                                    "SELECT id,(SELECT user_version FROM pragma_user_version),"
		                                    "(SELECT COUNT(*) FROM sqlite_master WHERE type='table') FROM face_groups",
		                                    -1, &read, NULL),
		                 "read original schema", __FILE__, __LINE__);
		df_expect_i32_eq(t, SQLITE_ROW, sqlite3_step(read), "original row remains", __FILE__, __LINE__);
		df_expect_bool_eq(t, true,
		                  sqlite3_column_int(read, 0) == 42 && sqlite3_column_int(read, 1) == version &&
		                      sqlite3_column_int(read, 2) == 1,
		                  "no data, version or tables changed", __FILE__, __LINE__);
		sqlite3_finalize(read);
		sqlite3_close(raw);
	}
}

/* ---- Tests 38..43 -------------------------------------------------------------------------------------------- */

typedef struct face_deletion_probe
{
	df_face_deletion request;
	int32_t calls;
	bool deleted;
} face_deletion_probe;

static void face_deletion_returned(df_ui_parcel* parcel)
{
	face_deletion_probe* probe = (face_deletion_probe*)(df_face_deletion*)parcel;
	++probe->calls;
	probe->deleted = probe->request.deleted;
}

static int32_t count_face_fixture_rows(sqlite3* db, bool stripped)
{
	sqlite3_stmt* rows = NULL;
	const char* sql = stripped ? "SELECT count(*) FROM item_properties WHERE properties = x'ff01fdff0142'"
	                           : "SELECT count(*) FROM item_properties WHERE properties = x'ff01fdff0142feff0143'";
	int32_t count = -1;
	if (sqlite3_prepare_v2(db, sql, -1, &rows, NULL) == SQLITE_OK && sqlite3_step(rows) == SQLITE_ROW)
	{
		count = sqlite3_column_int(rows, 0);
	}
	sqlite3_finalize(rows);
	return count;
}

/* docs/faces.md §3.1: a refused post, unreadable record, skipped update or failed commit must not look like a
   completed deletion. Put the failure after a full batch so the first batch must be rolled back too. */
static void should_roll_back_incomplete_face_data_deletion_and_allow_retry(dd_test* t)
{
	const df_async_mode previous = df_async_mode_now();
	df_database* const previous_db = df_async_test_database();
	df_async_set_mode(DF_ASYNC_DEFERRED);
	df_location_cache locations;
	df_location_cache_init(&locations);
	df_index_state index;
	df_index_state_init(&index, &locations);
	df_database db;
	df_database_init(&db, &index);
	df_database_serve(&db);
	df_async_set_test_database(&db);
	df_expect_bool_eq(t, false, df_database_delete_face_records(&db), "closed index", __FILE__, __LINE__);
	df_expect_i32_eq(t, SQLITE_OK, sqlite3_open(":memory:", &db.db), "private index", __FILE__, __LINE__);

	/* Packed v1 properties: an unknown property, then a face. The last row starts out malformed. */
	const char* fixture = "PRAGMA foreign_keys=ON;"
						  "CREATE TABLE item_properties(properties BLOB);"
						  "WITH RECURSIVE n(i) AS (VALUES(0) UNION ALL SELECT i+1 FROM n WHERE i<999)"
						  " INSERT INTO item_properties(rowid,properties) SELECT i,x'ff01fdff0142feff0143' FROM n;"
						  "INSERT INTO item_properties VALUES(x'ff01fe');"
						  "CREATE TABLE failure(mode INTEGER PRIMARY KEY); INSERT INTO failure VALUES(0);"
						  "CREATE TABLE deferred_check(id REFERENCES failure(mode) DEFERRABLE INITIALLY DEFERRED);"
						  "CREATE TRIGGER fault BEFORE UPDATE ON item_properties WHEN old.rowid=1000 BEGIN"
						  " SELECT RAISE(IGNORE) WHERE (SELECT mode FROM failure)=1;"
						  " INSERT INTO deferred_check SELECT -1 WHERE (SELECT mode FROM failure)=2; END;";
	df_expect_i32_eq(t, SQLITE_OK, sqlite3_exec(db.db, fixture, NULL, NULL, NULL), "seed the index", __FILE__,
	                 __LINE__);

	face_deletion_probe probe = {0};
	df_async_refuse_queue_for_tests(DF_QUEUE_DATABASE, true);
	df_async_refuse_ui_for_tests(true);
	df_face_search_delete_data(index.faces, &probe.request, face_deletion_returned);
	df_expect_i32_eq(t, 0, probe.calls, "the refused completion waits for the UI", __FILE__, __LINE__);
	df_async_refuse_ui_for_tests(false);
	df_async_refuse_queue_for_tests(DF_QUEUE_DATABASE, false);
	(void)df_async_drain_ui(64);
	df_expect_bool_eq(t, true, probe.calls == 1 && !probe.deleted, "queue refusal reaches the UI once", __FILE__,
	                  __LINE__);

	const char* attempts[] = {
		"SELECT 1",
		"UPDATE item_properties SET properties=x'ff01fdff0142feff0143' WHERE rowid=1000; UPDATE failure SET mode=1",
		"UPDATE failure SET mode=2",
		"UPDATE failure SET mode=0",
	};
	for (int32_t i = 0; i < 4; ++i)
	{
		df_expect_i32_eq(t, SQLITE_OK, sqlite3_exec(db.db, attempts[i], NULL, NULL, NULL), "configure the failure",
		                 __FILE__, __LINE__);
		df_face_search_delete_data(index.faces, &probe.request, face_deletion_returned);
		(void)df_async_drain_ui(64);
		df_expect_i32_eq(t, i + 1, probe.calls, "no completion before database work", __FILE__, __LINE__);
		(void)df_async_drain(64);
		df_expect_i32_eq(t, i + 2, probe.calls, "one completion per attempt", __FILE__, __LINE__);
		df_expect_bool_eq(t, i == 3, probe.deleted, "only the final retry commits", __FILE__, __LINE__);
		df_expect_bool_eq(t, true, sqlite3_get_autocommit(db.db) != 0, "no transaction left open", __FILE__, __LINE__);
		df_expect_i32_eq(t, i == 0 ? 1000 : 1001, count_face_fixture_rows(db.db, i == 3),
		                 "every face kept on failure, only unrelated metadata kept on success", __FILE__, __LINE__);
	}
	uint8_t path_buf[DF_PATH_CAP];
	const dd_string path = df_test_temps_next_path(df_cs(".db"), dd_slice_of(path_buf, sizeof path_buf));
	df_database_open_faces(&db, path);
	df_face_book* book = &index.faces->book;
	DD_EXPECT(t, df_face_book_create(book, df_cs("Ann")) != 0);
	df_database_perform_writes(&db);
	probe.request.forget = true;
	probe.request.book_generation = df_face_book_generation(book);
	DD_EXPECT(t, df_face_book_create(book, df_cs("Bob")) != 0);
	df_face_search_delete_data(index.faces, &probe.request, face_deletion_returned);
	(void)df_async_drain(64);
	DD_EXPECT(t, probe.deleted && !probe.request.forgotten);
	const df_roster* current = df_face_book_people(book);
	DD_EXPECT(t, current->people.count == 2);
	df_roster_release(current);
	probe.request.book_generation = df_face_book_generation(book);
	df_face_search_delete_data(index.faces, &probe.request, face_deletion_returned);
	(void)df_async_drain(64);
	DD_EXPECT(t, probe.deleted && probe.request.forgotten);
	df_database_perform_writes(&db);
	df_face_book disk;
	df_face_book_init(&disk);
	DD_EXPECT(t, df_face_database_load(&db.face_db, &disk));
	const df_roster* saved = df_face_book_people(&disk);
	DD_EXPECT(t, saved->people.count == 0);
	df_roster_release(saved);
	df_face_book_free(&disk);
	df_async_set_test_database(previous_db);
	df_database_destroy(&db);
	df_index_state_free(&index);
	df_location_cache_free(&locations);
	df_async_set_mode(previous);
}

static void should_keep_writing_after_a_face_database_commit_fails(dd_test* t)
{
	uint8_t db_buf[DF_PATH_CAP];
	const dd_string path = df_test_temps_next_path(df_cs(".db"), dd_slice_of(db_buf, sizeof db_buf));
	df_face_database db;
	df_face_database_init(&db);
	df_expect_bool_eq(t, true, df_face_database_open(&db, path, DF_FACE_DB_WRITE), "the face database opens", __FILE__,
	                  __LINE__);

	df_book_write change;
	df_book_write_init(&change);
	*(df_kept_person*)df_array_push(&change.people) = (df_kept_person){1u, df_intern(df_cs("Original"))};
	df_expect_bool_eq(t, true, df_face_database_write(&db, &change), "the initial change commits", __FILE__, __LINE__);

	/* A rollback-journal reader allows BEGIN IMMEDIATE and the update, but blocks COMMIT. */
	{
		sqlite3* reader = NULL;
		const int32_t opened = sqlite3_open((const char*)path.p, &reader);
		df_expect_i32_eq(t, SQLITE_OK, opened, "second connection opens", __FILE__, __LINE__);
		df_expect_i32_eq(t, SQLITE_OK, sqlite3_exec(reader, "BEGIN; SELECT * FROM face_people;", NULL, NULL, NULL),
		                 "second connection holds a read lock", __FILE__, __LINE__);
		((df_kept_person*)df_array_at(&change.people, 0))->name = df_intern(df_cs("Uncommitted"));
		df_expect_bool_eq(t, false, df_face_database_write(&db, &change),
		                  "the write cannot commit while the reader holds its lock", __FILE__, __LINE__);
		sqlite3_close_v2(reader);
	}

	df_face_book book;
	df_face_book_init(&book);
	df_expect_bool_eq(t, true, df_face_database_load(&db, &book), "the writer can still read", __FILE__, __LINE__);
	const df_roster* r1 = df_face_book_people(&book);
	if (r1->people.count >= 1)
	{
		df_expect_text_ieq(t, df_cs("Original"), ((const df_kept_person*)df_array_at(&r1->people, 0))->name,
		                   "failed change rolled back", __FILE__, __LINE__);
	}
	df_roster_release(r1);

	((df_kept_person*)df_array_at(&change.people, 0))->name = df_intern(df_cs("Committed"));
	df_expect_bool_eq(t, true, df_face_database_write(&db, &change), "the same connection can commit a later change",
	                  __FILE__, __LINE__);
	df_expect_bool_eq(t, true, df_face_database_load(&db, &book), "the later change can be read", __FILE__, __LINE__);
	const df_roster* r2 = df_face_book_people(&book);
	if (r2->people.count >= 1)
	{
		df_expect_text_ieq(t, df_cs("Committed"), ((const df_kept_person*)df_array_at(&r2->people, 0))->name,
		                   "later change persisted", __FILE__, __LINE__);
	}
	df_roster_release(r2);

	df_face_book_free(&book);
	df_book_write_free(&change);
	df_face_database_close(&db);
}

/* docs/faces.md#64-the-face-database: two windows on one profile - the first writes the face book, the second only
   reads it, sees what the first changes, and writes it once the first has closed, as the first left it. */
static void should_let_one_window_write_the_face_book_and_hand_it_over(dd_test* t)
{
	struct
	{
		df_index_state first_index;
	}* storage = dd_alloc(t->alloc, sizeof *storage);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}

	uint8_t folder_buf[DF_PATH_CAP];
	const dd_string folder = df_test_temps_next_folder(df_cs("faces-two-windows"),
	                                                   dd_slice_of(folder_buf, sizeof folder_buf));
	const dd_string path = intern_combine_path(folder, DF_FACE_DATABASE_FILE_NAME);

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_DEFERRED);

	df_location_cache locations;
	df_location_cache_init(&locations);
	df_index_state second_index;
	df_index_state_init(&storage->first_index, &locations);
	df_index_state_init(&second_index, &locations);

	df_database* first = dd_alloc(df_alloc(), sizeof(df_database));
	df_database second;
	df_database_init(first, &storage->first_index);
	df_database_init(&second, &second_index);
	DD_EXPECT_OK(t, df_database_open(first, folder, df_cs("first"), NULL));
	DD_EXPECT_OK(t, df_database_open(&second, folder, df_cs("second"), NULL));
	df_database_open_faces(first, path);
	df_database_open_faces(&second, path);

	df_face_search* writer = storage->first_index.faces;
	df_face_search* reader = second_index.faces;
	df_expect_bool_eq(t, true,
	                  df_face_search_book_state(writer) == DF_BOOK_KEEPING_KEPT &&
	                      df_face_search_book_state(reader) == DF_BOOK_KEEPING_SHARED &&
	                      df_face_book_is_read_only(&reader->book) && !df_face_search_can_change_book(reader) &&
	                      df_face_search_book_needs_polling(reader),
	                  "the first window writes the face book and the second only reads it", __FILE__, __LINE__);

	(void)df_face_book_create(&writer->book, df_cs("Ann"));
	df_database_perform_writes(first);
	df_database_poll_faces(&second);
	const df_roster* rr = df_face_book_people(&reader->book);
	df_expect_bool_eq(t, true, df_roster_named(rr, df_cs("Ann")) != NULL, "the reader sees what the writer changed",
	                  __FILE__, __LINE__);
	df_roster_release(rr);
	df_expect_u32_eq(t, 0u, df_face_book_create(&reader->book, df_cs("Bob")), "and cannot change it", __FILE__,
	                 __LINE__);

	df_database_destroy(first);
	dd_free(df_alloc(), first, sizeof(df_database));
	df_database_poll_faces(&second);
	const df_roster* rr2 = df_face_book_people(&reader->book);
	df_expect_bool_eq(t, true,
	                  df_face_search_book_state(reader) == DF_BOOK_KEEPING_KEPT &&
	                      !df_face_book_is_read_only(&reader->book) && df_roster_named(rr2, df_cs("Ann")) != NULL,
	                  "once the writer closes, the reader takes the book over as it was left", __FILE__, __LINE__);
	df_roster_release(rr2);
	df_expect_bool_eq(t, true, df_face_book_create(&reader->book, df_cs("Bob")) != 0u, "and can change it", __FILE__,
	                  __LINE__);
	df_database_perform_writes(&second);

	df_face_database check;
	df_face_database_init(&check);
	df_face_book disk;
	df_face_book_init(&disk);
	const bool check_ok = df_face_database_open(&check, path, DF_FACE_DB_READ) && df_face_database_load(&check, &disk);
	const df_roster* dr = df_face_book_people(&disk);
	df_expect_bool_eq(t, true,
	                  check_ok && df_roster_named(dr, df_cs("Ann")) != NULL &&
	                      df_roster_named(dr, df_cs("Bob")) != NULL,
	                  "which it then writes", __FILE__, __LINE__);
	df_roster_release(dr);
	df_face_book_free(&disk);
	df_face_database_close(&check);

	df_database_destroy(&second);
	df_index_state_free(&second_index);
	df_index_state_free(&storage->first_index);
	df_location_cache_free(&locations);
	df_async_set_mode(prev_mode);
	dd_free(t->alloc, storage, sizeof *storage);
}

/* docs/faces.md#64-the-face-database: a change that cannot be written leaves the book to be written whole as soon as it
   can be, and says meanwhile that it is not saved. */
static void should_write_the_face_book_whole_after_a_write_fails(dd_test* t)
{
	uint8_t folder_buf[DF_PATH_CAP];
	const dd_string folder = df_test_temps_next_folder(df_cs("faces-unsaved"),
	                                                   dd_slice_of(folder_buf, sizeof folder_buf));
	const dd_string path = intern_combine_path(folder, DF_FACE_DATABASE_FILE_NAME);

	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_DEFERRED);

	df_location_cache locations;
	df_location_cache_init(&locations);
	df_index_state index;
	df_index_state_init(&index, &locations);
	df_database db;
	df_database_init(&db, &index);
	DD_EXPECT_OK(t, df_database_open(&db, folder, df_cs("index"), NULL));
	df_database_open_faces(&db, path);

	df_face_search* faces = index.faces;
	(void)df_face_book_create(&faces->book, df_cs("Ann"));
	df_database_perform_writes(&db);
	{
		/* A rollback-journal reader allows the write's update, but blocks its COMMIT. */
		sqlite3* reader = NULL;
		const int32_t opened = sqlite3_open((const char*)path.p, &reader);
		df_expect_i32_eq(t, SQLITE_OK, opened, "second connection opens", __FILE__, __LINE__);
		df_expect_i32_eq(t, SQLITE_OK, sqlite3_exec(reader, "BEGIN; SELECT * FROM face_people;", NULL, NULL, NULL),
		                 "second connection holds a read lock", __FILE__, __LINE__);
		(void)df_face_book_create(&faces->book, df_cs("Bob"));
		df_database_perform_writes(&db);
		df_expect_bool_eq(t, true,
		                  df_face_search_book_state(faces) == DF_BOOK_KEEPING_UNSAVED &&
		                      df_face_search_book_needs_polling(faces),
		                  "the change waits, and the book says it is not saved yet", __FILE__, __LINE__);
		sqlite3_close_v2(reader);
	}
	df_database_poll_faces(&db);

	df_face_database check;
	df_face_database_init(&check);
	df_face_book disk;
	df_face_book_init(&disk);
	const bool check_ok = df_face_database_open(&check, path, DF_FACE_DB_READ) && df_face_database_load(&check, &disk);
	const df_roster* dr = df_face_book_people(&disk);
	df_expect_bool_eq(t, true,
	                  df_face_search_book_state(faces) == DF_BOOK_KEEPING_KEPT && check_ok &&
	                      df_roster_named(dr, df_cs("Ann")) != NULL && df_roster_named(dr, df_cs("Bob")) != NULL,
	                  "the book is written whole once it can be", __FILE__, __LINE__);
	df_roster_release(dr);
	df_face_book_free(&disk);
	df_face_database_close(&check);

	df_database_destroy(&db);
	df_index_state_free(&index);
	df_location_cache_free(&locations);
	df_async_set_mode(prev_mode);
}

/* docs/faces.md#64-the-face-database: a book another window writes refuses every change in this one. */
static void should_refuse_changes_to_a_read_only_face_book(dd_test* t)
{
	uint8_t p_buf[DF_PATH_CAP];
	df_face_book book;
	df_face_book_init(&book);
	const uint32_t ann = df_face_book_create(&book, df_cs("Ann"));
	const df_face_ref ref = {df_intern(df_test_temps_next_path(df_cs(".jpg"), dd_slice_of(p_buf, sizeof p_buf))),
	                         {0.1, 0.1, 0.2, 0.2},
	                         0,
	                         true,
	                         test_signature(1)};
	df_array csv;
	df_array_init(&csv, sizeof(uint8_t));
	DD_EXPECT_OK(t, df_face_book_to_csv(&book, &csv, NULL));
	df_face_book_set_read_only(&book, true);
	const uint64_t before = df_face_book_generation(&book);
	DD_EXPECT(t, !df_face_book_clear(&book, before));

	const df_roster* r = df_face_book_people(&book);
	df_expect_bool_eq(t, true,
	                  df_face_book_create(&book, df_cs("Bob")) == 0u &&
	                      !df_face_book_rename(&book, ann, df_cs("Anne"), false) &&
	                      !edit_faces_single(&book, &ref, 1, DF_FACE_ACTION_ASSIGN, ann, NULL) &&
	                      !df_face_book_import_csv(&book, dd_string_make(csv.p, csv.count)).ok &&
	                      df_face_book_generation(&book) == before && df_roster_named(r, df_cs("Ann")) != NULL,
	                  "nothing changes, not even a forget", __FILE__, __LINE__);
	df_roster_release(r);

	df_array_free(&csv);
	df_face_book_free(&book);
}

/* docs/faces.md#61-named-people: renaming someone pictures also name keeps the old name as a former name, so those
   pictures are still theirs. */
static void should_keep_a_former_name_when_renaming_someone_files_name(dd_test* t)
{
	df_face_book book;
	df_face_book_init(&book);
	const uint32_t ann = df_face_book_create(&book, df_cs("Ann Lee"));
	const uint32_t bob = df_face_book_create(&book, df_cs("Bob"));
	df_expect_bool_eq(t, true,
	                  df_face_book_rename(&book, ann, df_cs("Ann Smith"), true) &&
	                      df_face_book_rename(&book, bob, df_cs("Robert"), false),
	                  "both are renamed", __FILE__, __LINE__);
	const df_roster* roster = df_face_book_people(&book);
	const df_kept_person* found_ann = df_roster_named(roster, df_cs("Ann Lee"));
	df_expect_bool_eq(t, true,
	                  df_text_ieq(df_roster_canonical_name(roster, df_cs("ann lee")), df_cs("Ann Smith")) &&
	                      found_ann != NULL && found_ann->id == ann,
	                  "the old name still finds the person", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_roster_named(roster, df_cs("Bob")) != NULL,
	                  "a rename no file needs keeps no former name", __FILE__, __LINE__);
	df_roster_release(roster);
	df_face_book_free(&book);
}

static bool never_cancel(void* ctx)
{
	(void)ctx;
	return false;
}

typedef struct distinguish_ev_ctx
{
	df_rectd left;
	df_rectd right;
} distinguish_ev_ctx;

static void distinguish_regions_fn(void* ctx, dd_string path, df_picture_evidence* out)
{
	const distinguish_ev_ctx* c = (const distinguish_ev_ctx*)ctx;
	const dd_string name = sys_path_file_name(path);
	if (df_text_ieq(name, df_cs("two.jpg")))
	{
		*(df_faces_named_region*)df_array_push(&out->regions) = (df_faces_named_region){df_intern(df_cs("Zac")),
		                                                                                c->left};
		*(df_faces_named_region*)df_array_push(&out->regions) = (df_faces_named_region){df_intern(df_cs("Zac")),
		                                                                                c->right};
		out->year = 2001;
		out->names = df_intern(df_cs("Zac"));
	}
	else if (df_text_ieq(name, df_cs("corrected.jpg")))
	{
		*(df_faces_named_region*)df_array_push(&out->regions) = (df_faces_named_region){df_intern(df_cs("Zac")),
		                                                                                c->right};
		out->year = 2001;
		out->names = df_intern(df_cs("Zac"));
	}
	else if (df_text_ieq(name, df_cs("named.jpg")))
	{
		*(df_faces_named_region*)df_array_push(&out->regions) = (df_faces_named_region){df_intern(df_cs("Zac")),
		                                                                                c->left};
		out->year = 2001;
		out->names = df_intern(df_cs("Zac"));
	}
}

static uint32_t add_store_picture(df_face_store* store, dd_string path, const df_faces_found_face* faces, size_t count)
{
	const uint32_t first = df_face_store_face_count(store);
	df_faces_record record;
	df_faces_record_init(&record);
	record.model = df_faces_model_id();
	for (size_t i = 0; i < count; ++i)
	{
		df_faces_found_face* dst = df_array_push(&record.faces);
		if (dst != NULL)
		{
			df_faces_found_face_init(dst);
			(void)df_faces_found_face_copy(dst, &faces[i]);
		}
	}
	df_face_store_add(store, path, &record);
	df_faces_record_free(&record);
	return first;
}

static const df_face_person* find_overview_person(const df_overview* o, dd_string name)
{
	for (size_t i = 0; i < o->people.count; ++i)
	{
		const df_face_person* p = df_array_at(&o->people, i);
		if (df_text_ieq(p->name, name))
		{
			return p;
		}
	}
	return NULL;
}

static const df_person_member* overview_member_of_face(const df_overview* o, uint32_t face)
{
	const df_face_membership* m = df_overview_find_membership(o, face);
	if (m == NULL)
	{
		return NULL;
	}
	const df_face_person* p = df_array_at(&o->people, m->person);
	const df_array* list = m->confirmed ? &p->confirmed : &p->suggested;
	return df_array_at(list, m->offset);
}

static const df_face_person* overview_person_of_face(const df_overview* o, uint32_t face)
{
	const df_face_membership* m = df_overview_find_membership(o, face);
	return m != NULL ? (const df_face_person*)df_array_at(&o->people, m->person) : NULL;
}

static void should_distinguish_a_named_face_from_an_offer_and_a_contradicted_name(dd_test* t)
{
	df_face_store* store = df_face_store_create();
	df_face_book book;
	df_face_book_init(&book);
	const dd_string folder = df_intern(df_cs("C:\\pictures"));
	const df_rectd l = {0.1, 0.1, 0.2, 0.2};
	const df_rectd r = {0.6, 0.1, 0.2, 0.2};

	const uint32_t zac = df_face_book_create(&book, df_cs("Zac"));
	const uint32_t jana = df_face_book_create(&book, df_cs("Jana"));
	const df_faces_vector v1 = axis_vector(1, 0.01f, 1);
	const df_faces_vector v3 = axis_vector(3, 0.01f, 1);
	const df_faces_found_face face = face_like(&v1, l, true);
	const df_faces_found_face other = face_like(&v3, r, true);
	const df_faces_found_face two_faces[] = {face, other};

	const dd_string p_named = intern_combine_path(folder, df_cs("named.jpg"));
	const dd_string p_offered = intern_combine_path(folder, df_cs("offered.jpg"));
	const dd_string p_corrected = intern_combine_path(folder, df_cs("corrected.jpg"));
	const dd_string p_two = intern_combine_path(folder, df_cs("two.jpg"));
	const dd_string p_missing = intern_combine_path(folder, df_cs("missing.jpg"));
	const dd_string p_hidden = intern_combine_path(folder, df_cs("hidden.jpg"));

	const uint32_t named = add_store_picture(store, p_named, &face, 1);
	const uint32_t offered = add_store_picture(store, p_offered, &face, 1);
	const uint32_t corrected = add_store_picture(store, p_corrected, &other, 1);
	(void)add_store_picture(store, p_two, two_faces, 2);
	df_faces_found_face no_hash = face;
	df_faces_found_face_init(&no_hash);
	no_hash.box = face.box;
	no_hash.confidence = face.confidence;
	no_hash.frontal = face.frontal;
	no_hash.eye_distance = face.eye_distance;
	no_hash.flags = face.flags;
	const uint32_t missing = add_store_picture(store, p_missing, &no_hash, 1);
	const uint32_t hidden = add_store_picture(store, p_hidden, &face, 1);

	const df_face_ref corr_ref = {p_corrected, r, 0, false, {0}};
	const df_face_ref two_ref = {p_two, r, 1, false, {0}};
	const df_face_ref hid_ref = {p_hidden, l, 0, false, {0}};
	edit_faces_single(&book, &corr_ref, 1, DF_FACE_ACTION_ASSIGN, jana, NULL);
	edit_faces_single(&book, &two_ref, 1, DF_FACE_ACTION_ASSIGN, jana, NULL);
	edit_faces_single(&book, &hid_ref, 1, DF_FACE_ACTION_HIDE, 0, NULL);

	df_face_store_publish(store);
	distinguish_ev_ctx ev_ctx = {l, r};
	const df_overview* o = df_faces_make_overview(store, distinguish_regions_fn, &ev_ctx, &book, never_cancel, NULL,
	                                              df_faces_defaults(), NULL, NULL);
	if (!df_expect_bool_eq(t, true, o != NULL, "overview built", __FILE__, __LINE__))
	{
		df_face_book_free(&book);
		df_face_store_release(store);
		return;
	}

	const df_face_person* p = find_overview_person(o, df_cs("zac"));
	df_expect_bool_eq(t, true, p != NULL && p->id == zac && p->confirmed.count == 2u && p->suggested.count == 1u,
	                  "a single person for file and book names; an offer is separate", __FILE__, __LINE__);
	const df_person_member* mn = overview_member_of_face(o, named);
	df_expect_bool_eq(t, true, mn != NULL && mn->kind == DF_MEMBER_NAMED, "file is the evidence", __FILE__, __LINE__);
	const df_face_person* pc = overview_person_of_face(o, corrected);
	df_expect_bool_eq(t, true, pc != NULL && pc->id == jana, "the local correction takes precedence", __FILE__,
	                  __LINE__);
	df_expect_bool_eq(t, true, df_overview_file_name_contradicted(o, p_corrected, df_cs("ZAC")),
	                  "the file name is superseded", __FILE__, __LINE__);
	df_expect_bool_eq(t, false, df_overview_file_name_contradicted(o, p_two, df_cs("Zac")),
	                  "the second region still counts", __FILE__, __LINE__);
	df_expect_bool_eq(t, true,
	                  o->unknown.count == 1u && *(const uint32_t*)df_array_at(&o->unknown, 0) == missing &&
	                      overview_member_of_face(o, offered) != NULL,
	                  "Unknown keeps the missing hash, not the face offered to Zac", __FILE__, __LINE__);
	df_expect_bool_eq(t, true, o->hidden.count == 1u && *(const uint32_t*)df_array_at(&o->hidden, 0) == hidden,
	                  "only the explicitly hidden face", __FILE__, __LINE__);

	df_array overlay;
	df_array_init(&overlay, sizeof(df_face_on_picture));
	DD_EXPECT_OK(t, df_faces_on_picture(store, o, &book, p_offered, &overlay));
	df_expect_bool_eq(t, true,
	                  overlay.count == 1u && ((const df_face_on_picture*)df_array_at(&overlay, 0))->offered &&
	                      df_text_ieq(((const df_face_on_picture*)df_array_at(&overlay, 0))->name, df_cs("Zac")),
	                  "the photo can label an offer tentatively, never as a confirmation", __FILE__, __LINE__);
	df_array_clear(&overlay);
	DD_EXPECT_OK(t, df_faces_on_picture(store, o, &book, p_hidden, &overlay));
	df_expect_size_eq(t, 0, overlay.count, "no overlay on the hidden face", __FILE__, __LINE__);
	df_array_free(&overlay);

	df_overview_release(o);
	df_face_book_free(&book);
	df_face_store_release(store);
}

typedef struct lent_pieces
{
	uint8_t done[100];
	int32_t repeats;
	bool returned;
	int32_t late_calls;
} lent_pieces;

static void do_lent_piece(void* task_ctx, size_t begin, size_t end)
{
	lent_pieces* lp = (lent_pieces*)task_ctx;
	if (lp->returned)
	{
		lp->late_calls += 1;
	}
	for (size_t i = begin; i < end && i < sizeof lp->done; ++i)
	{
		lp->repeats += lp->done[i];
		lp->done[i] = 1;
	}
}

/* The overview's thread waits for the pieces of its work, not for the helpers it lends them to: one the pool has yet to
   run, or never runs, holds nothing up, and one that starts after the pass has returned finds nothing to do. */
static void should_finish_lent_face_work_whose_helpers_have_not_run(dd_test* t)
{
	const df_async_mode prev_mode = df_async_mode_now();
	df_async_set_mode(DF_ASYNC_DEFERRED);

	lent_pieces lp;
	memset(&lp, 0, sizeof lp);
	df_faces_lend_work_for_test(sizeof lp.done, do_lent_piece, &lp);
	lp.returned = true;

	size_t done = 0;
	for (size_t i = 0; i < sizeof lp.done; ++i)
	{
		done += lp.done[i];
	}
	df_expect_size_eq(t, sizeof lp.done, done, "every piece is done before the pass returns", __FILE__, __LINE__);
	df_expect_i32_eq(t, 0, lp.repeats, "no piece is done twice", __FILE__, __LINE__);

	df_expect_bool_eq(t, true, df_async_drain(64) > 0, "the helpers run after the pass has returned", __FILE__,
	                  __LINE__);
	df_expect_i32_eq(t, 0, lp.late_calls, "a helper that starts late does no piece", __FILE__, __LINE__);

	df_async_set_mode(prev_mode);
}

/* ---- Suite registration -------------------------------------------------------------------------------------- */

static const dd_test_case faces_cases[] = {
	{"Should roll back incomplete face data deletion and allow retry",
     should_roll_back_incomplete_face_data_deletion_and_allow_retry},
	{"Should distinguish a named face from an offer and a contradicted name",
     should_distinguish_a_named_face_from_an_offer_and_a_contradicted_name},
	{"Should pack a face record as the index keeps it", should_pack_a_face_record_as_the_index_keeps_it},
	{"Should keep the marks on faces found again", should_keep_the_marks_on_faces_found_again},
	{"Should read a video at the first key frame of each part",
     should_read_a_video_at_the_first_key_frame_of_each_part},
	{"Should make one record of a video's frames", should_make_one_record_of_a_videos_frames},
	{"Should read a picture's faces into its record", should_read_a_pictures_faces_into_its_record},
	{"Should recover small faces without replacing primary detections",
     should_recover_small_faces_without_replacing_primary_detections},
	{"Should keep faces in the store by picture", should_keep_faces_in_the_store_by_picture},
	{"Should find each picture's latest faces as the store grows",
     should_find_each_pictures_latest_faces_as_the_store_grows},
	{"Should gather the people of each picture", should_gather_the_people_of_each_picture},
	{"Should put away the faces of pictures the index no longer holds",
     should_put_away_the_faces_of_pictures_the_index_no_longer_holds},
	{"Should scan for a kind turned on while a pass waits to run",
     should_scan_for_a_kind_turned_on_while_a_pass_waits_to_run},
	{"Should read a video's faces from its key frames", should_read_a_videos_faces_from_its_key_frames},
	{"Should tell the window of face scan progress a few times a second",
     should_tell_the_window_of_face_scan_progress_a_few_times_a_second},
	{"Should overlap face and file scans only on seek-free storage",
     should_overlap_face_and_file_scans_only_on_seek_free_storage},
	{"Should undo a face placement as one book edit", should_undo_a_face_placement_as_one_book_edit},
	{"Should combine face people and undo as one database edit",
     should_combine_face_people_and_undo_as_one_database_edit},
	{"Should combine file-only face names", should_combine_file_only_face_names},
	{"Should restore combined face names from CSV", should_restore_combined_face_names_from_csv},
	{"Should migrate an older face database without losing evidence",
     should_migrate_an_older_face_database_without_losing_evidence},
	{"Should keep every mark of a version 4 face database and let it mark not faces",
     should_keep_every_mark_of_a_version_4_face_database_and_let_it_mark_not_faces},
	{"Should round trip the face book as CSV", should_round_trip_the_face_book_as_csv},
	{"Should refuse invalid face CSV without changing the book",
     should_refuse_invalid_face_csv_without_changing_the_book},
	{"Should keep the face book in its own database", should_keep_the_face_book_in_its_own_database},
	{"Should backfill face signatures without choosing between conflicting marks",
     should_backfill_face_signatures_without_choosing_between_conflicting_marks},
	{"Should keep face marks with pictures as they move and change",
     should_keep_marks_with_pictures_as_they_move_and_change},
	{"Should refuse an incompatible face database without changing it", should_refuse_an_incompatible_face_database},
	{"Should let one window write the face book and hand it over",
     should_let_one_window_write_the_face_book_and_hand_it_over},
	{"Should write the face book whole after a write fails", should_write_the_face_book_whole_after_a_write_fails},
	{"Should refuse changes to a read-only face book", should_refuse_changes_to_a_read_only_face_book},
	{"Should keep a former name when renaming someone files name in face data",
     should_keep_a_former_name_when_renaming_someone_files_name},
	{"Should keep writing after a face database commit fails", should_keep_writing_after_a_face_database_commit_fails},
	{"Should embed a face alike whatever the decode's orientation",
     should_embed_a_face_alike_whatever_the_decodes_orientation},
	{"Should hold the face networks only while they are used", should_hold_the_face_networks_only_while_they_are_used},
	{"Should quantize face hashes closely", should_quantize_face_hashes_closely},
	{"Should measure how square-on a face is", should_measure_how_square_on_a_face_is},
	{"Should keep a face tile inside its picture", should_keep_a_face_tile_inside_its_picture},
	{"Should turn face regions upright and back", should_turn_face_regions_upright_and_back},
	{"Should read where a face region is by the shape it was measured on",
     should_read_where_a_face_region_is_by_the_shape_it_was_measured_on},
	{"Should pack face regions as the file states them", should_pack_face_regions_as_the_file_states_them},
	{"Should read the people a picture's metadata names and their face regions",
     should_read_the_people_a_pictures_metadata_names},
	{"Should detect the face in a portrait", should_detect_the_face_in_a_portrait},
	{"Should detect faces whatever the picture's orientation", should_detect_faces_whatever_the_pictures_orientation},
	{"Should detect faces alike in planar and packed decodes", should_detect_faces_alike_in_planar_and_packed_decodes},
	{"Should detect faces in a picture larger than the detector reads",
     should_detect_faces_in_a_picture_larger_than_the_detector_reads},
	{"Should detect no face where there is none", should_detect_no_face_where_there_is_none},
	{"Should finish lent face work whose helpers have not run",
     should_finish_lent_face_work_whose_helpers_have_not_run},
};

const dd_test_suite df_test_faces_suite = {
	"faces",
	faces_cases,
	sizeof faces_cases / sizeof faces_cases[0],
};
