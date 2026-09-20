// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Assertion helpers over dd_test.h that every test file asserts through.
// Holds no test itself; the taxonomy is documented in docs/testing.md.

#ifndef DF_TEST_H
#define DF_TEST_H

#include "dd_test.h"
#include "df_base.h"
#include "files.h"
#include "libdesktop/draw/surface.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/number.h"
#include "model_location.h"
#include "model_property.h"
#include "ui_controls.h"

#include <math.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* Case-insensitive text equality check (C++ assert_equal(string_view, string_view)).
   Records the first failure in t->message; returns true on match. */
static inline bool df_expect_text_ieq(dd_test* t, dd_string expected, dd_string actual, const char* name,
                                      const char* file, int line)
{
	t->checks += 1;
	if (df_text_ieq(expected, actual))
	{
		return true;
	}
	if (dd_test_first_failure(t))
	{
		const size_t shown_e = expected.len < 200 ? expected.len : 200;
		const size_t shown_a = actual.len < 200 ? actual.len : 200;
		(void)snprintf(t->message, sizeof t->message, "%.200s:%d: %.200s: expected \"%.*s\"%s, got \"%.*s\"%s",
		               dd_test_leaf(file), line, name != NULL ? name : "", (int)shown_e,
		               expected.p != NULL ? (const char*)expected.p : "", shown_e < expected.len ? "..." : "",
		               (int)shown_a, actual.p != NULL ? (const char*)actual.p : "", shown_a < actual.len ? "..." : "");
	}
	return false;
}

/* Case-insensitive text inequality check (C++ assert_not_equal(string_view, string_view)). */
static inline bool df_expect_text_ineq(dd_test* t, dd_string unexpected, dd_string actual, const char* name,
                                       const char* file, int line)
{
	t->checks += 1;
	if (!df_text_ieq(unexpected, actual))
	{
		return true;
	}
	if (dd_test_first_failure(t))
	{
		const size_t shown = actual.len < 200 ? actual.len : 200;
		(void)snprintf(t->message, sizeof t->message, "%.200s:%d: %.200s: expected not \"%.*s\"%s",
		               dd_test_leaf(file), line, name != NULL ? name : "", (int)shown,
		               actual.p != NULL ? (const char*)actual.p : "", shown < actual.len ? "..." : "");
	}
	return false;
}

/* Exact byte-for-byte text equality check (C++ assert_equal_strict). */
static inline bool df_expect_text_eq(dd_test* t, dd_string expected, dd_string actual, const char* name,
                                     const char* file, int line)
{
	t->checks += 1;
	if (dd_string_eq(expected, actual))
	{
		return true;
	}
	if (dd_test_first_failure(t))
	{
		const size_t shown_e = expected.len < 200 ? expected.len : 200;
		const size_t shown_a = actual.len < 200 ? actual.len : 200;
		(void)snprintf(t->message, sizeof t->message, "%.200s:%d: %.200s: expected \"%.*s\"%s, got \"%.*s\"%s",
		               dd_test_leaf(file), line, name != NULL ? name : "", (int)shown_e,
		               expected.p != NULL ? (const char*)expected.p : "", shown_e < expected.len ? "..." : "",
		               (int)shown_a, actual.p != NULL ? (const char*)actual.p : "", shown_a < actual.len ? "..." : "");
	}
	return false;
}

static inline bool df_expect_bool_eq(dd_test* t, bool expected, bool actual, const char* name, const char* file,
                                     int line)
{
	t->checks += 1;
	if (expected == actual)
	{
		return true;
	}
	if (dd_test_first_failure(t))
	{
		(void)snprintf(t->message, sizeof t->message, "%.200s:%d: %.200s: expected %s, got %s", dd_test_leaf(file),
		               line, name != NULL ? name : "", expected ? "true" : "false", actual ? "true" : "false");
	}
	return false;
}

/* The integer checks report through the message here, with the name and the file's leaf bounded, rather than through
   dd_test_expect_i64 and dd_test_expect_u64, which print the name unbounded. */
static inline bool df_expect_i64_value(dd_test* t, int64_t expected, int64_t actual, const char* name, const char* file,
                                       int line)
{
	t->checks += 1;
	if (expected == actual)
	{
		return true;
	}
	if (dd_test_first_failure(t))
	{
		(void)snprintf(t->message, sizeof t->message, "%.200s:%d: expected %" PRId64 ", got %" PRId64 " (%.200s)",
		               dd_test_leaf(file), line, expected, actual, name != NULL ? name : "");
	}
	return false;
}

static inline bool df_expect_u64_value(dd_test* t, uint64_t expected, uint64_t actual, const char* name, const char* file,
                                       int line)
{
	t->checks += 1;
	if (expected == actual)
	{
		return true;
	}
	if (dd_test_first_failure(t))
	{
		(void)snprintf(t->message, sizeof t->message, "%.200s:%d: expected %" PRIu64 ", got %" PRIu64 " (%.200s)",
		               dd_test_leaf(file), line, expected, actual, name != NULL ? name : "");
	}
	return false;
}

static inline bool df_expect_i32_eq(dd_test* t, int32_t expected, int32_t actual, const char* name, const char* file,
                                    int line)
{
	return df_expect_i64_value(t, (int64_t)expected, (int64_t)actual, name, file, line);
}

static inline bool df_expect_i64_eq(dd_test* t, int64_t expected, int64_t actual, const char* name, const char* file,
                                    int line)
{
	return df_expect_i64_value(t, expected, actual, name, file, line);
}

static inline bool df_expect_u32_eq(dd_test* t, uint32_t expected, uint32_t actual, const char* name, const char* file,
                                    int line)
{
	return df_expect_u64_value(t, (uint64_t)expected, (uint64_t)actual, name, file, line);
}

static inline bool df_expect_u64_eq(dd_test* t, uint64_t expected, uint64_t actual, const char* name, const char* file,
                                    int line)
{
	return df_expect_u64_value(t, expected, actual, name, file, line);
}

static inline bool df_expect_size_eq(dd_test* t, size_t expected, size_t actual, const char* name, const char* file,
                                     int line)
{
	return df_expect_u64_value(t, (uint64_t)expected, (uint64_t)actual, name, file, line);
}

/* Double equality formatted to 5 decimals (C++ assert_equal(double, double)). */
static inline bool df_expect_f64_eq(dd_test* t, double expected, double actual, const char* name, const char* file,
                                    int line)
{
	uint8_t buf_e[TXT_NUMBER_DOUBLE_TEXT_MAX];
	uint8_t buf_a[TXT_NUMBER_DOUBLE_TEXT_MAX];
	dd_string str_e = df_string_empty();
	dd_string str_a = df_string_empty();
	(void)txt_number_double_text(expected, 5, dd_slice_of(buf_e, sizeof buf_e), &str_e);
	(void)txt_number_double_text(actual, 5, dd_slice_of(buf_a, sizeof buf_a), &str_a);
	return df_expect_text_ieq(t, str_e, str_a, name, file, line);
}

/* Double nearness check rejecting NaN/Inf and negative tolerance (C++ assert_near). */
static inline bool df_expect_near(dd_test* t, double expected, double actual, double tolerance, const char* name,
                                  const char* file, int line)
{
	t->checks += 1;
	if (isfinite(expected) && isfinite(actual) && isfinite(tolerance) && tolerance >= 0.0 &&
	    fabs(expected - actual) <= tolerance)
	{
		return true;
	}
	if (dd_test_first_failure(t))
	{
		(void)snprintf(t->message, sizeof t->message, "%s:%d: %s: expected %.9g within %.3g, got %.9g",
		               dd_test_leaf(file), line, name != NULL ? name : "", expected, tolerance, actual);
	}
	return false;
}

/* Exact date comparison in sys 100-ns units since 1601-01-01 (C++ assert_equal(core::date_t, core::date_t)). */
static inline bool df_expect_date_eq(dd_test* t, int64_t expected, int64_t actual, const char* name, const char* file,
                                     int line)
{
	t->checks += 1;
	if (expected == actual)
	{
		return true;
	}
	if (dd_test_first_failure(t))
	{
		uint8_t buf_e[TXT_DATE_XMP_MAX];
		uint8_t buf_a[TXT_DATE_XMP_MAX];
		size_t len_e = 0;
		size_t len_a = 0;
		const txt_date de = {(uint64_t)expected};
		const txt_date da = {(uint64_t)actual};
		(void)txt_date_to_xmp(de, dd_slice_of(buf_e, sizeof buf_e), &len_e);
		(void)txt_date_to_xmp(da, dd_slice_of(buf_a, sizeof buf_a), &len_a);
		(void)snprintf(t->message, sizeof t->message, "%s:%d: %s: expected '%.*s' (%" PRId64 "), got '%.*s' (%" PRId64 ")",
		               dd_test_leaf(file), line, name != NULL ? name : "", (int)len_e, (const char*)buf_e, expected,
		               (int)len_a, (const char*)buf_a, actual);
	}
	return false;
}

/* GPS coordinate comparison via DMS formatting (C++ assert_equal(gps_coordinate, gps_coordinate)). */
static inline bool df_expect_gps_eq(dd_test* t, df_gps expected, df_gps actual, const char* name, const char* file,
                                    int line)
{
	uint8_t buf_e[64];
	uint8_t buf_a[64];
	const dd_string lat_e = df_gps_decimal_to_dms_str(expected.latitude, true, dd_slice_of(buf_e, sizeof buf_e));
	const dd_string lat_a = df_gps_decimal_to_dms_str(actual.latitude, true, dd_slice_of(buf_a, sizeof buf_a));
	if (!df_expect_text_ieq(t, lat_e, lat_a, name, file, line))
	{
		return false;
	}
	const dd_string lon_e = df_gps_decimal_to_dms_str(expected.longitude, false, dd_slice_of(buf_e, sizeof buf_e));
	const dd_string lon_a = df_gps_decimal_to_dms_str(actual.longitude, false, dd_slice_of(buf_a, sizeof buf_a));
	return df_expect_text_ieq(t, lon_e, lon_a, name, file, line);
}

/* Number pair comparison (C++ assert_equal(core::xy8, core::xy8)). */
static inline bool df_expect_xy16_eq(dd_test* t, df_xy16 expected, df_xy16 actual, const char* name, const char* file,
                                     int line)
{
	uint8_t buf_e[32];
	uint8_t buf_a[32];
	const dd_string se = df_xy16_str(expected, dd_slice_of(buf_e, sizeof buf_e));
	const dd_string sa = df_xy16_str(actual, dd_slice_of(buf_a, sizeof buf_a));
	return df_expect_text_ieq(t, se, sa, name, file, line);
}

/* Orientation comparison (C++ assert_equal(core::orientation, core::orientation)). */
static inline bool df_expect_orientation_eq(dd_test* t, dd_orientation expected, dd_orientation actual,
                                            const char* name, const char* file, int line)
{
	return df_expect_text_ieq(t, df_orientation_to_string(expected), df_orientation_to_string(actual), name, file, line);
}

/* Image pixel comparison (C++ assert_equal(const_image_ptr, const_image_ptr)). */
static inline bool df_expect_image_eq(dd_test* t, const df_image* expected, const df_image* actual, const char* name,
                                      const char* file, int line)
{
	if (!df_expect_bool_eq(t, true, expected != NULL && actual != NULL, name, file, line))
	{
		return false;
	}
	if (!df_expect_i32_eq(t, expected->pixels.width, actual->pixels.width, name, file, line))
	{
		return false;
	}
	if (!df_expect_i32_eq(t, expected->pixels.height, actual->pixels.height, name, file, line))
	{
		return false;
	}
	const dd_image_view va = df_image_view(expected);
	const dd_image_view vb = df_image_view(actual);
	const draw_pixel_difference diff = draw_surface_pixel_difference(&va, &vb);
	return df_expect_bool_eq(t, true, diff == DRAW_DIFFERENCE_EQUAL, name, file, line);
}

#ifdef __cplusplus
}
#endif

#endif
