// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Duplicate prediction and presence. Groups the index by identity - byte-identical CRC, then
// perceptual hash within capture time and picture shape - to predict duplicate sets, asks for the
// hashes a set still needs, and answers whether an item is already present in the collection.

#ifndef DF_MODEL_INDEX_DUPLICATES_H
#define DF_MODEL_INDEX_DUPLICATES_H

#include "df_base.h"
#include "model_items.h"

#ifdef __cplusplus
extern "C"
{
#endif

struct df_index_state;

enum
{
	/* Capture time is recorded to the second and cameras shoot faster than that. A picture that matches
	   more than this many others in the SAME orientation under one timestamp is a burst frame rather than
	   a re-save (docs/collections.md section 7.3). */
	DF_MAX_SIMILAR_PICTURES_AT_ONE_CAPTURE_TIME = 2,

	/* A work bound, not a judgement: past this a capture time is unambiguously continuous shooting. */
	DF_MAX_PHOTOS_SHARING_CAPTURE_TIME = 8,

	/* Bounded batch of phash requests per predictions pass. */
	DF_MAX_PHASH_REQUESTS_PER_PASS = 256
};

typedef struct df_duplicate_item_entry
{
	dd_string path; /* interned */
	df_index_file file;
} df_duplicate_item_entry;

/* Collects all collection files belonging to duplicate group into out (initialized df_array of
   df_duplicate_item_entry). Read-only; safe on UI thread for tooltips. */
dd_status df_index_state_duplicate_list(struct df_index_state* self, uint32_t group, df_array* out);

/* Recomputes exact and perceptual duplicate sets across the collection and queues phash computation
   for incomplete capture-time buckets. */
void df_index_state_update_predictions(struct df_index_state* self);

/* Queues perceptual hash computation for requests (df_array of df_phash_request; ownership of requests'
   contents is taken by this call). */
void df_index_state_queue_calc_perceptual_hashes(struct df_index_state* self, df_array* requests);

/* Evaluates presence and duplicate info for items against the collection on DF_QUEUE_INDEX_PRESENCE_SINGLE
   and posts updates back to the UI thread. UI thread only. Only the newest request waits; it is held in the index's
   slot, which df_index_state_clear_presence frees once the queue has stopped. */
void df_index_state_queue_update_presence(struct df_index_state* self, const df_item_set* items);
void df_index_state_clear_presence(struct df_index_state* self);
void df_index_state_set_test_presence_target(df_item_set* items);

/* One file to look for in the collection by its contents. */
typedef struct df_identical_request
{
	dd_string path; /* interned */
	uint64_t size;
	dd_string copy; /* out: interned path of another collection file of the same size and checksum; empty for none */
	/* The search's own */
	uint32_t next; /* 1-based next request of the same size; 0 ends the chain */
	uint32_t crc32c;
	bool crc_tried;
	bool crc_known;
} df_identical_request;

/* Fills copy for each of count requests, zero-initialized but for path and size. Only a file whose size a request
   shares is compared, by the index's checksum where it has one and otherwise by reading it, so worker threads only. An
   online-only file without a checksum is not fetched to compare it. Cancelling leaves the rest without a copy. */
dd_status df_index_state_find_identical(struct df_index_state* self, df_identical_request* requests, size_t count,
                                        const df_cancel* cancel, uint32_t cancel_gen);

/* Test hook invoked after choosing a perceptual anchor and before reading its hash. */
typedef void df_duplicate_anchor_hook_fn(void* ctx, const df_index_file* anchor);
void df_index_state_set_test_after_duplicate_anchor_hook(df_duplicate_anchor_hook_fn* fn, void* ctx);

#ifdef __cplusplus
}
#endif

#endif
