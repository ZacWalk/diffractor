// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Top-N selection for statistical summaries.

#include "util_top.h"

#include "libdesktop/text/compare.h"

static int32_t cmp_by_count_then_word(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const df_text_word_count* l = (const df_text_word_count*)a;
	const df_text_word_count* r = (const df_text_word_count*)b;
	if (l->count != r->count)
	{
		return l->count > r->count ? -1 : 1;
	}
	return txt_icmp(l->word, r->word);
}

static int32_t cmp_word_only(void* ctx, const void* a, const void* b)
{
	(void)ctx;
	const dd_string* l = (const dd_string*)a;
	const dd_string* r = (const dd_string*)b;
	return txt_icmp(*l, *r);
}

dd_status df_top_strings(const df_text_word_counts* counts, size_t limit, df_array* out)
{
	LD_CHECK(counts != NULL);
	LD_CHECK(out != NULL);
	LD_CHECK(out->stride == sizeof(dd_string));

	if (limit == 0 || counts->entries.count == 0)
	{
		return DD_OK;
	}

	df_array copy;
	df_array_init(&copy, sizeof(df_text_word_count));
	dd_status st = df_array_copy(&copy, &counts->entries);
	if (st != DD_OK)
	{
		return st;
	}

	st = df_array_sort(&copy, cmp_by_count_then_word, NULL);
	if (st != DD_OK)
	{
		df_array_free(&copy);
		return st;
	}

	const size_t result_count = df_min_size(limit, copy.count);
	st = df_array_reserve(out, result_count);
	if (st != DD_OK)
	{
		df_array_free(&copy);
		return st;
	}

	for (size_t i = 0; i < result_count; i++)
	{
		const df_text_word_count* item = (const df_text_word_count*)df_array_at(&copy, i);
		dd_string* dst = (dd_string*)df_array_push(out);
		*dst = item->word;
	}

	df_array_free(&copy);
	return df_array_sort(out, cmp_word_only, NULL);
}
