// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Render tracker modules directly in libopenmpt, placed at any sample exactly; the UI reads snapshots,
// never the live decoder. The module's details include how its patterns play each sample or instrument, and
// which channels they leave empty.

#include "av_tracker.h"
#include "av_format.h"

#include "libdesktop/sys/file.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/text/compare.h"

#include <libopenmpt/libopenmpt.h>
#include <libopenmpt/libopenmpt_ext.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

enum
{
	DF_TRACKER_MAX_MODULE_BYTES = 64u * 1024u * 1024u,
	DF_TRACKER_CACHE_FRAMES = DF_TRACKER_SAMPLE_RATE * 4,
	DF_TRACKER_SNAPSHOT_FRAMES = DF_TRACKER_SAMPLE_RATE / 100,
	DF_TRACKER_MAX_USE_CELLS = 4000000
};

static const double DF_TRACKER_MAX_PLACE_SECONDS = 30.0;

typedef struct tracker_snapshot
{
	uint64_t first;
	uint64_t end;
	df_tracker_frame_state state;
} tracker_snapshot;

typedef struct tracker_pattern_slot
{
	int32_t index;
	const df_tracker_pattern* pattern;
} tracker_pattern_slot;

struct df_tracker_tune_render
{
	df_shared shared;
	dd_string path; /* interned */
	bool has_file;
	dd_file_reader file;

	sys_mutex render_mutex;
	openmpt_module_ext* mod_ext;
	openmpt_module* mod;
	openmpt_module_ext_interface_interactive interactive;
	bool has_interactive;
	bool loaded;
	bool ok;
	uint64_t next_sample;
	uint64_t cache_start;
	df_array pcm; /* float */
	df_tracker_channel_mix applied_mix;
	const df_tracker_pattern* pattern;
	int32_t order;
	int32_t row;
	const df_tracker_pattern* previous_pattern;
	int32_t previous_row;
	const df_tracker_pattern* next_pattern;
	df_array formatted; /* tracker_pattern_slot */

	sys_mutex data_mutex;
	const df_tracker_tune_details* details;
	df_array frames; /* tracker_snapshot */
	df_tracker_channel_mix mix;
	uint64_t revision;
};

static dd_string arena_copy_cstr(dd_arena* arena, const char* s)
{
	if (s == NULL || s[0] == '\0')
	{
		return df_string_empty();
	}
	const size_t len = strlen(s);
	uint8_t* dst = (uint8_t*)dd_arena_alloc(arena, len + 1u, 1u);
	if (dst == NULL)
	{
		return df_string_empty();
	}
	memcpy(dst, s, len + 1u);
	return dd_string_make((const uint8_t*)dst, len);
}

static dd_string arena_copy_openmpt_str(dd_arena* arena, const char* s)
{
	if (s == NULL)
	{
		return df_string_empty();
	}
	const dd_string res = arena_copy_cstr(arena, s);
	openmpt_free_string(s);
	return res;
}

/* ---- Details, Mix, Pattern, Frame State ---------------------------------------------------------------------- */

static void details_release_cb(df_shared* s)
{
	df_tracker_tune_details* d = (df_tracker_tune_details*)(void*)s;
	df_array_free(&d->channels);
	df_array_free(&d->empty_channels);
	df_array_free(&d->samples);
	df_array_free(&d->instruments);
	df_array_free(&d->sample_use);
	df_array_free(&d->instrument_use);
	df_array_free(&d->orders);
	dd_arena_free(&d->arena);
}

const df_tracker_tune_details* df_tracker_tune_details_retain(const df_tracker_tune_details* d)
{
	return d != NULL ? (const df_tracker_tune_details*)(const void*)df_shared_retain(&d->shared) : NULL;
}

void df_tracker_tune_details_release(const df_tracker_tune_details* d)
{
	if (d != NULL)
	{
		df_shared_release(&d->shared);
	}
}

void df_tracker_channel_mix_init(df_tracker_channel_mix* mix)
{
	LD_CHECK(mix != NULL);
	memset(mix, 0, sizeof(*mix));
	df_array_init(&mix->muted, sizeof(uint8_t));
	mix->solo = -1;
}

void df_tracker_channel_mix_free(df_tracker_channel_mix* mix)
{
	if (mix != NULL)
	{
		df_array_free(&mix->muted);
		mix->solo = -1;
	}
}

dd_status df_tracker_channel_mix_copy(df_tracker_channel_mix* dst, const df_tracker_channel_mix* src)
{
	LD_CHECK(dst != NULL);
	LD_CHECK(src != NULL);
	if (dst->muted.stride == 0)
	{
		df_array_init(&dst->muted, sizeof(uint8_t));
	}
	const dd_status st = df_array_copy(&dst->muted, &src->muted);
	if (st == DD_OK)
	{
		dst->solo = src->solo;
	}
	return st;
}

bool df_tracker_channel_mix_equal(const df_tracker_channel_mix* a, const df_tracker_channel_mix* b)
{
	if (a->solo != b->solo || a->muted.count != b->muted.count)
	{
		return false;
	}
	if (a->muted.count == 0)
	{
		return true;
	}
	return memcmp(a->muted.p, b->muted.p, a->muted.count) == 0;
}

bool df_tracker_channel_mix_is_silent(const df_tracker_channel_mix* mix, int32_t channel)
{
	if (mix->solo >= 0)
	{
		return channel != mix->solo;
	}
	if (channel >= 0 && (size_t)channel < mix->muted.count)
	{
		const uint8_t* m = (const uint8_t*)df_array_at(&mix->muted, (size_t)channel);
		return *m != 0;
	}
	return false;
}

static void pattern_release_cb(df_shared* s)
{
	df_tracker_pattern* p = (df_tracker_pattern*)(void*)s;
	df_array_free(&p->cells);
	dd_arena_free(&p->text_arena);
}

const df_tracker_pattern* df_tracker_pattern_retain(const df_tracker_pattern* p)
{
	return p != NULL ? (const df_tracker_pattern*)(const void*)df_shared_retain(&p->shared) : NULL;
}

void df_tracker_pattern_release(const df_tracker_pattern* p)
{
	if (p != NULL)
	{
		df_shared_release(&p->shared);
	}
}

void df_tracker_frame_state_init(df_tracker_frame_state* state)
{
	LD_CHECK(state != NULL);
	memset(state, 0, sizeof(*state));
	df_array_init(&state->levels, sizeof(float));
}

void df_tracker_frame_state_free(df_tracker_frame_state* state)
{
	if (state == NULL)
	{
		return;
	}
	df_array_free(&state->levels);
	df_tracker_pattern_release(state->pattern);
	df_tracker_pattern_release(state->previous_pattern);
	df_tracker_pattern_release(state->next_pattern);
	state->pattern = NULL;
	state->previous_pattern = NULL;
	state->next_pattern = NULL;
}

dd_status df_tracker_frame_state_copy(df_tracker_frame_state* dst, const df_tracker_frame_state* src)
{
	LD_CHECK(dst != NULL);
	LD_CHECK(src != NULL);
	if (dst->levels.stride == 0)
	{
		df_array_init(&dst->levels, sizeof(float));
	}
	const dd_status st = df_array_copy(&dst->levels, &src->levels);
	if (st != DD_OK)
	{
		return st;
	}
	const df_tracker_pattern* new_pat = df_tracker_pattern_retain(src->pattern);
	const df_tracker_pattern* new_prev = df_tracker_pattern_retain(src->previous_pattern);
	const df_tracker_pattern* new_next = df_tracker_pattern_retain(src->next_pattern);

	df_tracker_pattern_release(dst->pattern);
	df_tracker_pattern_release(dst->previous_pattern);
	df_tracker_pattern_release(dst->next_pattern);

	dst->order = src->order;
	dst->row = src->row;
	dst->row_progress = src->row_progress;
	dst->speed = src->speed;
	dst->tempo = src->tempo;
	dst->pattern = new_pat;
	dst->previous_pattern = new_prev;
	dst->previous_row = src->previous_row;
	dst->next_pattern = new_next;
	return DD_OK;
}

/* ---- Helpers ------------------------------------------------------------------------------------------------- */

bool df_is_tracker_extension(dd_string extension)
{
	if (extension.len > 0 && extension.p[0] == '.')
	{
		extension.p += 1;
		extension.len -= 1;
	}
	if (extension.len == 0)
	{
		return false;
	}

	const char* exts = openmpt_get_supported_extensions();
	if (exts == NULL)
	{
		return false;
	}

	bool found = false;
	const char* cur = exts;
	while (*cur != '\0')
	{
		const char* sep = strchr(cur, ';');
		const size_t len = sep != NULL ? (size_t)(sep - cur) : strlen(cur);
		if (df_text_ieq(extension, dd_string_make((const uint8_t*)cur, len)))
		{
			found = true;
			break;
		}
		if (sep == NULL)
		{
			break;
		}
		cur = sep + 1;
	}

	openmpt_free_string(exts);
	return found;
}

static void read_bank_use(openmpt_module* mod, int32_t bank_size, df_array* out_use)
{
	const int32_t channels = df_max_i32(0, openmpt_module_get_num_channels(mod));
	if (bank_size <= 0 || channels <= 0)
	{
		return;
	}

	const size_t use_count = (size_t)bank_size;
	const size_t heard_len = use_count * (size_t)channels;
	const dd_allocator* alloc = df_alloc();

	uint8_t* heard = (uint8_t*)alloc->alloc(alloc->ctx, heard_len);
	int32_t* last = (int32_t*)alloc->alloc(alloc->ctx, (size_t)channels * sizeof(int32_t));
	if (heard == NULL || last == NULL || df_array_reserve(out_use, use_count) != DD_OK)
	{
		if (heard != NULL)
		{
			alloc->free(alloc->ctx, heard, heard_len);
		}
		if (last != NULL)
		{
			alloc->free(alloc->ctx, last, (size_t)channels * sizeof(int32_t));
		}
		return;
	}

	memset(heard, 0, heard_len);
	memset(last, 0, (size_t)channels * sizeof(int32_t));
	for (size_t i = 0; i < use_count; ++i)
	{
		(void)df_array_push(out_use);
	}

	const int32_t num_orders = openmpt_module_get_num_orders(mod);
	int64_t cells = 0;
	bool overflowed = false;

	for (int32_t o = 0; o < num_orders && !overflowed; ++o)
	{
		const int32_t pattern = openmpt_module_get_order_pattern(mod, o);
		const int32_t rows = openmpt_module_get_pattern_num_rows(mod, pattern);
		cells += (int64_t)rows * (int64_t)channels;
		if (cells > DF_TRACKER_MAX_USE_CELLS)
		{
			overflowed = true;
			break;
		}

		for (int32_t r = 0; r < rows; ++r)
		{
			for (int32_t c = 0; c < channels; ++c)
			{
				const int32_t inst = openmpt_module_get_pattern_row_channel_command(mod, pattern, r, c,
				                                                                    OPENMPT_MODULE_COMMAND_INSTRUMENT);
				if (inst > 0)
				{
					last[c] = inst;
				}
				const int32_t note = openmpt_module_get_pattern_row_channel_command(mod, pattern, r, c,
				                                                                    OPENMPT_MODULE_COMMAND_NOTE);
				const int32_t entry = last[c] - 1;
				if (note < 1 || note > DF_TRACKER_HIGHEST_NOTE || entry < 0 || entry >= bank_size)
				{
					continue;
				}

				df_tracker_bank_use* u = (df_tracker_bank_use*)df_array_at(out_use, (size_t)entry);
				u->lowest = u->notes == 0 ? note : df_min_i32(u->lowest, note);
				u->highest = df_max_i32(u->highest, note);
				++u->notes;
				heard[(size_t)entry * (size_t)channels + (size_t)c] = 1u;
			}
		}
	}

	if (overflowed)
	{
		df_array_clear(out_use);
	}
	else
	{
		for (size_t i = 0; i < use_count; ++i)
		{
			int32_t ch_count = 0;
			const uint8_t* row_heard = heard + i * (size_t)channels;
			for (int32_t c = 0; c < channels; ++c)
			{
				if (row_heard[c] != 0)
				{
					++ch_count;
				}
			}
			df_tracker_bank_use* u = (df_tracker_bank_use*)df_array_at(out_use, i);
			u->channels = ch_count;
		}
	}

	alloc->free(alloc->ctx, last, (size_t)channels * sizeof(int32_t));
	alloc->free(alloc->ctx, heard, heard_len);
}

static void read_empty_channels(openmpt_module* mod, df_array* out_empty)
{
	const int32_t channels = df_max_i32(0, openmpt_module_get_num_channels(mod));
	if (channels <= 0 || df_array_reserve(out_empty, (size_t)channels) != DD_OK)
	{
		return;
	}

	for (int32_t c = 0; c < channels; ++c)
	{
		uint8_t* v = (uint8_t*)df_array_push(out_empty);
		*v = 1u;
	}

	df_hash seen_patterns;
	df_hash_init(&seen_patterns);

	const int32_t num_orders = openmpt_module_get_num_orders(mod);
	int64_t cells = 0;
	bool overflowed = false;

	for (int32_t o = 0; o < num_orders && !overflowed; ++o)
	{
		const int32_t pattern = openmpt_module_get_order_pattern(mod, o);
		const uint64_t key = (uint64_t)(uint32_t)pattern + 1u;
		if (df_hash_get(&seen_patterns, key, NULL))
		{
			continue;
		}
		if (df_hash_put(&seen_patterns, key, 1u) != DD_OK)
		{
			overflowed = true;
			break;
		}

		const int32_t rows = openmpt_module_get_pattern_num_rows(mod, pattern);
		cells += (int64_t)rows * (int64_t)channels;
		if (cells > DF_TRACKER_MAX_USE_CELLS)
		{
			overflowed = true;
			break;
		}

		for (int32_t r = 0; r < rows; ++r)
		{
			for (int32_t c = 0; c < channels; ++c)
			{
				uint8_t* emp = (uint8_t*)df_array_at(out_empty, (size_t)c);
				if (*emp == 0)
				{
					continue;
				}
				if (openmpt_module_get_pattern_row_channel_command(mod, pattern, r, c, OPENMPT_MODULE_COMMAND_NOTE) !=
				        0 ||
				    openmpt_module_get_pattern_row_channel_command(mod, pattern, r, c,
				                                                   OPENMPT_MODULE_COMMAND_INSTRUMENT) != 0 ||
				    openmpt_module_get_pattern_row_channel_command(mod, pattern, r, c,
				                                                   OPENMPT_MODULE_COMMAND_VOLUMEEFFECT) != 0 ||
				    openmpt_module_get_pattern_row_channel_command(mod, pattern, r, c, OPENMPT_MODULE_COMMAND_EFFECT) !=
				        0)
				{
					*emp = 0u;
				}
			}
		}
	}

	df_hash_free(&seen_patterns);
	if (overflowed)
	{
		df_array_clear(out_empty);
	}
}

static int32_t playable_order(openmpt_module* mod, int32_t from, int32_t step)
{
	const int32_t skip_marker = 0xFFFE;
	const int32_t num_orders = openmpt_module_get_num_orders(mod);

	for (; from >= 0 && from < num_orders; from += step)
	{
		const int32_t pattern = openmpt_module_get_order_pattern(mod, from);
		if (pattern == skip_marker)
		{
			continue;
		}
		return openmpt_module_get_pattern_num_rows(mod, pattern) > 0 ? from : -1;
	}
	return -1;
}

static void openmpt_log_ignore(const char* message, void* user)
{
	(void)message;
	(void)user;
}

static int openmpt_error_ignore(int error, void* user)
{
	(void)error;
	(void)user;
	return OPENMPT_ERROR_FUNC_RESULT_DEFAULT;
}

/* ---- Render lifecycle ---------------------------------------------------------------------------------------- */

static void tracker_render_release_cb(df_shared* s)
{
	df_tracker_tune_render* self = (df_tracker_tune_render*)(void*)s;

	if (self->mod_ext != NULL)
	{
		openmpt_module_ext_destroy(self->mod_ext);
		self->mod_ext = NULL;
		self->mod = NULL;
	}
	df_array_free(&self->pcm);
	df_tracker_channel_mix_free(&self->applied_mix);
	df_tracker_pattern_release(self->pattern);
	df_tracker_pattern_release(self->previous_pattern);
	df_tracker_pattern_release(self->next_pattern);
	for (size_t i = 0; i < self->formatted.count; ++i)
	{
		tracker_pattern_slot* slot = (tracker_pattern_slot*)df_array_at(&self->formatted, i);
		df_tracker_pattern_release(slot->pattern);
	}
	df_array_free(&self->formatted);

	df_tracker_tune_details_release(self->details);
	for (size_t i = 0; i < self->frames.count; ++i)
	{
		tracker_snapshot* snap = (tracker_snapshot*)df_array_at(&self->frames, i);
		df_tracker_frame_state_free(&snap->state);
	}
	df_array_free(&self->frames);
	df_tracker_channel_mix_free(&self->mix);
}

df_tracker_tune_render* df_tracker_tune_render_create(dd_string path, const dd_file_reader* optional_file)
{
	df_tracker_tune_render* self = (df_tracker_tune_render*)(void*)df_shared_alloc(sizeof(*self),
	                                                                               DF_SHARED_TRACKER_RENDER,
	                                                                               tracker_render_release_cb);
	if (self == NULL)
	{
		return NULL;
	}

	self->path = df_intern(path);
	if (optional_file != NULL)
	{
		self->has_file = true;
		self->file = *optional_file;
	}
	self->order = -1;
	df_array_init(&self->pcm, sizeof(float));
	df_tracker_channel_mix_init(&self->applied_mix);
	df_array_init(&self->formatted, sizeof(tracker_pattern_slot));
	df_array_init(&self->frames, sizeof(tracker_snapshot));
	df_tracker_channel_mix_init(&self->mix);
	return self;
}

const df_tracker_tune_render* df_tracker_tune_render_retain(const df_tracker_tune_render* render)
{
	return render != NULL ? (const df_tracker_tune_render*)(const void*)df_shared_retain(&render->shared) : NULL;
}

void df_tracker_tune_render_release(const df_tracker_tune_render* render)
{
	if (render != NULL)
	{
		df_shared_release(&render->shared);
	}
}

bool df_tracker_tune_render_load(df_tracker_tune_render* render)
{
	if (render == NULL)
	{
		return false;
	}

	sys_mutex_lock_exclusive(&render->render_mutex);
	if (render->loaded)
	{
		const bool ok = render->ok;
		sys_mutex_unlock_exclusive(&render->render_mutex);
		return ok;
	}
	render->loaded = true;

	const dd_allocator* alloc = df_alloc();
	uint8_t* bytes = NULL;
	size_t bytes_len = 0;

	if (render->has_file)
	{
		const uint64_t sz = render->file.size != NULL ? render->file.size(render->file.ctx) : 0u;
		if (sz > 0 && sz < DF_TRACKER_MAX_MODULE_BYTES)
		{
			bytes_len = (size_t)sz;
			bytes = (uint8_t*)alloc->alloc(alloc->ctx, bytes_len);
			if (bytes != NULL)
			{
				size_t done = 0;
				while (done < bytes_len)
				{
					size_t got = 0;
					const dd_status st = render->file.read_at(render->file.ctx, (uint64_t)done,
					                                          dd_slice_of(bytes + done, bytes_len - done), &got);
					if (st != DD_OK || got == 0)
					{
						break;
					}
					done += got;
				}
				if (done != bytes_len)
				{
					alloc->free(alloc->ctx, bytes, bytes_len);
					bytes = NULL;
					bytes_len = 0;
				}
			}
		}
		render->has_file = false;
	}
	else
	{
		sys_file file;
		memset(&file, 0, sizeof(file));
		sys_open_mode mode;
		memset(&mode, 0, sizeof(mode));
		mode.access = SYS_ACCESS_READ;
		mode.disposition = SYS_OPEN_EXISTING;
		mode.share = SYS_SHARE_ALL;
		mode.sequential = true;

		if (sys_file_open(render->path, mode, &file, NULL) == DD_OK)
		{
			uint64_t sz = 0;
			if (sys_file_size(&file, &sz, NULL) == DD_OK && sz > 0 && sz < DF_TRACKER_MAX_MODULE_BYTES)
			{
				bytes_len = (size_t)sz;
				bytes = (uint8_t*)alloc->alloc(alloc->ctx, bytes_len);
				if (bytes != NULL)
				{
					size_t got = 0;
					if (sys_file_read_at(&file, 0, dd_slice_of(bytes, bytes_len), &got, NULL) != DD_OK ||
					    got != bytes_len)
					{
						alloc->free(alloc->ctx, bytes, bytes_len);
						bytes = NULL;
						bytes_len = 0;
					}
				}
			}
			sys_file_close(&file);
		}
	}

	if (bytes == NULL || bytes_len == 0 || bytes_len >= DF_TRACKER_MAX_MODULE_BYTES)
	{
		if (bytes != NULL)
		{
			alloc->free(alloc->ctx, bytes, bytes_len);
		}
		df_log(df_cs("df_tracker_tune_render_load"), df_cs("could not read tracker module, or it exceeds 64 MiB"));
		sys_mutex_unlock_exclusive(&render->render_mutex);
		return false;
	}

	const openmpt_module_initial_ctl ctls[] = {
		{"load.skip_plugins", "1"}, {"dither", "0"}, {"seek.sync_samples", "1"}, {"play.at_end", "stop"}, {NULL, NULL},
	};

	int err = 0;
	const char* err_msg = NULL;
	openmpt_module_ext* mod_ext = openmpt_module_ext_create_from_memory(bytes, bytes_len, openmpt_log_ignore, NULL,
	                                                                    openmpt_error_ignore, NULL, &err, &err_msg,
	                                                                    ctls);
	alloc->free(alloc->ctx, bytes, bytes_len);

	if (mod_ext == NULL)
	{
		if (err_msg != NULL)
		{
			df_log(df_cs("df_tracker_tune_render_load"), df_cs(err_msg));
			openmpt_free_string(err_msg);
		}
		sys_mutex_unlock_exclusive(&render->render_mutex);
		return false;
	}

	openmpt_module* mod = openmpt_module_ext_get_module(mod_ext);
	(void)openmpt_module_set_repeat_count(mod, 0);

	openmpt_module_ext_interface_interactive interactive;
	memset(&interactive, 0, sizeof(interactive));
	const bool has_interactive = openmpt_module_ext_get_interface(mod_ext, LIBOPENMPT_EXT_C_INTERFACE_INTERACTIVE,
	                                                              &interactive, sizeof(interactive)) != 0;

	df_tracker_tune_details* details = (df_tracker_tune_details*)(void*)df_shared_alloc(sizeof(*details),
	                                                                                    DF_SHARED_TRACKER_DETAILS,
	                                                                                    details_release_cb);
	if (details == NULL)
	{
		openmpt_module_ext_destroy(mod_ext);
		sys_mutex_unlock_exclusive(&render->render_mutex);
		return false;
	}

	dd_arena_init_growable(&details->arena, df_alloc(), 4096u);
	df_array_init(&details->channels, sizeof(dd_string));
	df_array_init(&details->empty_channels, sizeof(uint8_t));
	df_array_init(&details->samples, sizeof(dd_string));
	df_array_init(&details->instruments, sizeof(dd_string));
	df_array_init(&details->sample_use, sizeof(df_tracker_bank_use));
	df_array_init(&details->instrument_use, sizeof(df_tracker_bank_use));
	df_array_init(&details->orders, sizeof(int32_t));

	details->title = arena_copy_openmpt_str(&details->arena, openmpt_module_get_metadata(mod, "title"));
	details->artist = arena_copy_openmpt_str(&details->arena, openmpt_module_get_metadata(mod, "artist"));
	details->type = arena_copy_openmpt_str(&details->arena, openmpt_module_get_metadata(mod, "type_long"));
	details->tracker = arena_copy_openmpt_str(&details->arena, openmpt_module_get_metadata(mod, "tracker"));
	details->message = arena_copy_openmpt_str(&details->arena, openmpt_module_get_metadata(mod, "message_raw"));
	details->date = arena_copy_openmpt_str(&details->arena, openmpt_module_get_metadata(mod, "date"));
	details->duration = openmpt_module_get_duration_seconds(mod);

	const int32_t num_channels = openmpt_module_get_num_channels(mod);
	for (int32_t c = 0; c < num_channels; ++c)
	{
		dd_string* s = (dd_string*)df_array_push(&details->channels);
		if (s != NULL)
		{
			*s = arena_copy_openmpt_str(&details->arena, openmpt_module_get_channel_name(mod, c));
		}
	}
	read_empty_channels(mod, &details->empty_channels);

	const int32_t num_samples = openmpt_module_get_num_samples(mod);
	for (int32_t i = 0; i < num_samples; ++i)
	{
		dd_string* s = (dd_string*)df_array_push(&details->samples);
		if (s != NULL)
		{
			*s = arena_copy_openmpt_str(&details->arena, openmpt_module_get_sample_name(mod, i));
		}
	}

	const int32_t num_instruments = openmpt_module_get_num_instruments(mod);
	for (int32_t i = 0; i < num_instruments; ++i)
	{
		dd_string* s = (dd_string*)df_array_push(&details->instruments);
		if (s != NULL)
		{
			*s = arena_copy_openmpt_str(&details->arena, openmpt_module_get_instrument_name(mod, i));
		}
	}

	details->patterns = openmpt_module_get_num_patterns(mod);
	const int32_t num_orders = openmpt_module_get_num_orders(mod);
	for (int32_t o = 0; o < num_orders; ++o)
	{
		int32_t* ord = (int32_t*)df_array_push(&details->orders);
		if (ord != NULL)
		{
			*ord = openmpt_module_get_order_pattern(mod, o);
		}
	}

	for (int32_t p = 0; p < details->patterns && details->cell.len == 0; ++p)
	{
		if (openmpt_module_get_pattern_num_rows(mod, p) > 0)
		{
			details->cell = arena_copy_openmpt_str(&details->arena,
			                                       openmpt_module_format_pattern_row_channel(mod, p, 0, 0, 0, 1));
		}
	}

	if (num_instruments > 0)
	{
		read_bank_use(mod, num_instruments, &details->instrument_use);
	}
	else
	{
		read_bank_use(mod, num_samples, &details->sample_use);
	}

	if (!isfinite(details->duration) || details->duration <= 0.0 ||
	    details->duration * (double)DF_TRACKER_SAMPLE_RATE > (double)((UINT32_MAX - 36u) / (2u * sizeof(float))) ||
	    details->channels.count == 0 || !has_interactive)
	{
		df_tracker_tune_details_release(details);
		openmpt_module_ext_destroy(mod_ext);
		df_log(df_cs("df_tracker_tune_render_load"),
		       df_cs("tracker module has no finite playable timeline or channel interface"));
		sys_mutex_unlock_exclusive(&render->render_mutex);
		return false;
	}

	if (df_array_reserve(&render->pcm, (size_t)DF_TRACKER_CACHE_FRAMES * 2u) != DD_OK)
	{
		df_tracker_tune_details_release(details);
		openmpt_module_ext_destroy(mod_ext);
		sys_mutex_unlock_exclusive(&render->render_mutex);
		return false;
	}
	render->pcm.count = (size_t)DF_TRACKER_CACHE_FRAMES * 2u;

	render->mod_ext = mod_ext;
	render->mod = mod;
	render->interactive = interactive;
	render->has_interactive = has_interactive;

	sys_mutex_lock_exclusive(&render->data_mutex);
	render->details = details;
	sys_mutex_unlock_exclusive(&render->data_mutex);

	render->ok = true;
	sys_mutex_unlock_exclusive(&render->render_mutex);
	return true;
}

df_rendered_audio_format df_tracker_tune_render_format(const df_tracker_tune_render* render)
{
	(void)render;
	df_rendered_audio_format fmt;
	fmt.sample_rate = DF_TRACKER_SAMPLE_RATE;
	fmt.channels = 2;
	return fmt;
}

const df_tracker_tune_details* df_tracker_tune_render_details(df_tracker_tune_render* render)
{
	if (render == NULL)
	{
		return NULL;
	}
	sys_mutex_lock_shared(&render->data_mutex);
	const df_tracker_tune_details* d = df_tracker_tune_details_retain(render->details);
	sys_mutex_unlock_shared(&render->data_mutex);
	return d;
}

uint64_t df_tracker_tune_render_sample_count(df_tracker_tune_render* render)
{
	const df_tracker_tune_details* d = df_tracker_tune_render_details(render);
	if (d == NULL)
	{
		return 0;
	}
	const uint64_t count = (uint64_t)ceil(d->duration * (double)DF_TRACKER_SAMPLE_RATE);
	df_tracker_tune_details_release(d);
	return count;
}

dd_string df_tracker_tune_render_path(const df_tracker_tune_render* render)
{
	return render != NULL ? render->path : df_string_empty();
}

void df_tracker_tune_render_mix(df_tracker_tune_render* render, const df_tracker_channel_mix* mix)
{
	if (render == NULL || mix == NULL)
	{
		return;
	}
	sys_mutex_lock_exclusive(&render->data_mutex);
	(void)df_tracker_channel_mix_copy(&render->mix, mix);
	sys_mutex_unlock_exclusive(&render->data_mutex);
}

uint64_t df_tracker_tune_render_revision(df_tracker_tune_render* render)
{
	if (render == NULL)
	{
		return 0;
	}
	sys_mutex_lock_shared(&render->data_mutex);
	const uint64_t rev = render->revision;
	sys_mutex_unlock_shared(&render->data_mutex);
	return rev;
}

static void place_module(df_tracker_tune_render* render, uint64_t first)
{
	openmpt_module* mod = render->mod;
	const double target = (double)first / (double)DF_TRACKER_SAMPLE_RATE;

	double back = 0.0;
	double placed = openmpt_module_set_position_seconds(mod, target);

	while (placed > target && target - back > 0.0)
	{
		back = back > 0.0 ? back * 2.0 : 0.25;
		const double seek_to = target - back > 0.0 ? target - back : 0.0;
		placed = openmpt_module_set_position_seconds(mod, seek_to);
	}

	const double delta = df_clamp_f64(target - placed, 0.0, DF_TRACKER_MAX_PLACE_SECONDS);
	uint64_t skip = (uint64_t)llround(delta * (double)DF_TRACKER_SAMPLE_RATE);
	float unheard[DF_TRACKER_SNAPSHOT_FRAMES * 2];

	while (skip > 0)
	{
		const size_t chunk = (size_t)(skip < DF_TRACKER_SNAPSHOT_FRAMES ? skip : DF_TRACKER_SNAPSHOT_FRAMES);
		const size_t got = openmpt_module_read_interleaved_float_stereo(mod, DF_TRACKER_SAMPLE_RATE, chunk, unheard);
		if (got == 0)
		{
			break;
		}
		skip -= got;
	}
}

static const df_tracker_pattern* formatted_pattern(df_tracker_tune_render* render, int32_t index)
{
	for (size_t i = 0; i < render->formatted.count; ++i)
	{
		const tracker_pattern_slot* slot = (const tracker_pattern_slot*)df_array_at(&render->formatted, i);
		if (slot->index == index)
		{
			return df_tracker_pattern_retain(slot->pattern);
		}
	}

	openmpt_module* mod = render->mod;
	if (index < 0 || index >= openmpt_module_get_num_patterns(mod))
	{
		return NULL;
	}

	df_tracker_pattern* pattern = (df_tracker_pattern*)(void*)df_shared_alloc(sizeof(*pattern),
	                                                                          DF_SHARED_TRACKER_PATTERN,
	                                                                          pattern_release_cb);
	if (pattern == NULL)
	{
		return NULL;
	}

	pattern->index = index;
	pattern->rows = openmpt_module_get_pattern_num_rows(mod, index);
	pattern->channels = openmpt_module_get_num_channels(mod);
	dd_arena_init_growable(&pattern->text_arena, df_alloc(), 4096u);
	df_array_init(&pattern->cells, sizeof(df_tracker_pattern_cell));

	const size_t total_cells = (size_t)pattern->rows * (size_t)pattern->channels;
	if (df_array_reserve(&pattern->cells, total_cells) == DD_OK)
	{
		for (int32_t r = 0; r < pattern->rows; ++r)
		{
			for (int32_t c = 0; c < pattern->channels; ++c)
			{
				df_tracker_pattern_cell* cell = (df_tracker_pattern_cell*)df_array_push(&pattern->cells);
				cell->text = arena_copy_openmpt_str(&pattern->text_arena,
				                                    openmpt_module_format_pattern_row_channel(mod, index, r, c, 0, 1));
				cell->highlight = arena_copy_openmpt_str(&pattern->text_arena,
				                                         openmpt_module_highlight_pattern_row_channel(mod, index, r, c,
				                                                                                      0, 1));
				cell->instrument = openmpt_module_get_pattern_row_channel_command(mod, index, r, c,
				                                                                  OPENMPT_MODULE_COMMAND_INSTRUMENT);
			}
		}
	}

	tracker_pattern_slot* slot = (tracker_pattern_slot*)df_array_push(&render->formatted);
	if (slot != NULL)
	{
		slot->index = index;
		slot->pattern = df_tracker_pattern_retain(pattern);
	}

	return pattern;
}

static void publish_frame(df_tracker_tune_render* render, uint64_t first, uint64_t end)
{
	openmpt_module* mod = render->mod;
	const int32_t order = openmpt_module_get_current_order(mod);
	const int32_t index = openmpt_module_get_current_pattern(mod);

	if (order != render->order || render->pattern == NULL || render->pattern->index != index)
	{
		if (render->order >= 0 && render->pattern != NULL)
		{
			df_tracker_pattern_release(render->previous_pattern);
			render->previous_pattern = df_tracker_pattern_retain(render->pattern);
			render->previous_row = render->row;
		}
		else
		{
			const int32_t before = playable_order(mod, order - 1, -1);
			df_tracker_pattern_release(render->previous_pattern);
			render->previous_pattern = before >= 0
			                               ? formatted_pattern(render, openmpt_module_get_order_pattern(mod, before))
			                               : NULL;
			render->previous_row = render->previous_pattern != NULL ? render->previous_pattern->rows - 1 : 0;
		}

		const int32_t after = playable_order(mod, order + 1, 1);
		df_tracker_pattern_release(render->pattern);
		render->pattern = formatted_pattern(render, index);
		df_tracker_pattern_release(render->next_pattern);
		render->next_pattern = after >= 0 ? formatted_pattern(render, openmpt_module_get_order_pattern(mod, after))
		                                  : NULL;
		render->order = order;

		size_t i = 0;
		while (i < render->formatted.count)
		{
			tracker_pattern_slot* slot = (tracker_pattern_slot*)df_array_at(&render->formatted, i);
			if (slot->pattern != render->pattern && slot->pattern != render->previous_pattern &&
			    slot->pattern != render->next_pattern)
			{
				df_tracker_pattern_release(slot->pattern);
				df_array_remove(&render->formatted, i);
			}
			else
			{
				++i;
			}
		}
	}

	df_tracker_frame_state state;
	df_tracker_frame_state_init(&state);
	state.order = order;
	state.row = render->row = openmpt_module_get_current_row(mod);
	state.speed = openmpt_module_get_current_speed(mod);
	state.tempo = openmpt_module_get_current_tempo2(mod);
	state.pattern = df_tracker_pattern_retain(render->pattern);
	state.previous_pattern = df_tracker_pattern_retain(render->previous_pattern);
	state.previous_row = render->previous_row;
	state.next_pattern = df_tracker_pattern_retain(render->next_pattern);

	const int32_t num_channels = openmpt_module_get_num_channels(mod);
	if (num_channels > 0 && df_array_reserve(&state.levels, (size_t)num_channels) == DD_OK)
	{
		for (int32_t c = 0; c < num_channels; ++c)
		{
			float* lvl = (float*)df_array_push(&state.levels);
			*lvl = openmpt_module_get_current_channel_vu_mono(mod, c);
		}
	}

	sys_mutex_lock_exclusive(&render->data_mutex);
	tracker_snapshot* snap = (tracker_snapshot*)df_array_push(&render->frames);
	if (snap != NULL)
	{
		snap->first = first;
		snap->end = end;
		snap->state = state;
	}
	else
	{
		df_tracker_frame_state_free(&state);
	}
	++render->revision;

	const uint64_t oldest = render->next_sample > DF_TRACKER_CACHE_FRAMES
	                            ? render->next_sample - DF_TRACKER_CACHE_FRAMES
	                            : 0u;
	size_t drop = 0;
	while (drop < render->frames.count)
	{
		tracker_snapshot* front = (tracker_snapshot*)df_array_at(&render->frames, drop);
		if (front->end >= oldest)
		{
			break;
		}
		df_tracker_frame_state_free(&front->state);
		++drop;
	}
	if (drop > 0)
	{
		df_array_remove_range(&render->frames, 0, drop);
	}
	sys_mutex_unlock_exclusive(&render->data_mutex);
}

size_t df_tracker_tune_render_read(df_tracker_tune_render* render, uint64_t first, dd_slice_f32 out)
{
	if (!df_tracker_tune_render_load(render))
	{
		return 0;
	}

	sys_mutex_lock_exclusive(&render->render_mutex);
	if (!render->ok)
	{
		sys_mutex_unlock_exclusive(&render->render_mutex);
		return 0;
	}

	const size_t count = out.len / 2u;
	const uint64_t total = df_tracker_tune_render_sample_count(render);
	if (first >= total || count == 0 || out.p == NULL)
	{
		sys_mutex_unlock_exclusive(&render->render_mutex);
		return 0;
	}

	const uint64_t avail = total - first;
	const uint64_t end = first + ((uint64_t)count < avail ? (uint64_t)count : avail);

	df_tracker_channel_mix mix;
	df_tracker_channel_mix_init(&mix);
	sys_mutex_lock_shared(&render->data_mutex);
	(void)df_tracker_channel_mix_copy(&mix, &render->mix);
	sys_mutex_unlock_shared(&render->data_mutex);

	if (!df_tracker_channel_mix_equal(&mix, &render->applied_mix))
	{
		const int32_t num_channels = openmpt_module_get_num_channels(render->mod);
		for (int32_t c = 0; c < num_channels; ++c)
		{
			render->interactive.set_channel_mute_status(render->mod_ext, c, df_tracker_channel_mix_is_silent(&mix, c));
		}
		(void)df_tracker_channel_mix_copy(&render->applied_mix, &mix);
		render->cache_start = render->next_sample;
	}
	df_tracker_channel_mix_free(&mix);

	if (first < render->cache_start || first > render->next_sample)
	{
		place_module(render, first);
		render->cache_start = render->next_sample = first;
		df_tracker_pattern_release(render->pattern);
		render->pattern = NULL;
		render->order = -1;

		sys_mutex_lock_exclusive(&render->data_mutex);
		for (size_t i = 0; i < render->frames.count; ++i)
		{
			tracker_snapshot* snap = (tracker_snapshot*)df_array_at(&render->frames, i);
			df_tracker_frame_state_free(&snap->state);
		}
		df_array_clear(&render->frames);
		++render->revision;
		sys_mutex_unlock_exclusive(&render->data_mutex);
	}

	float* pcm_buf = (float*)(void*)render->pcm.p;
	size_t copied = 0;

	while (first + (uint64_t)copied < end)
	{
		const uint64_t at = first + (uint64_t)copied;
		if (at < render->next_sample)
		{
			const uint64_t n64 = (render->next_sample - at) < (end - at) ? (render->next_sample - at) : (end - at);
			const size_t n = (size_t)n64;
			for (size_t i = 0; i < n; ++i)
			{
				const size_t slot = (size_t)((at + (uint64_t)i) % DF_TRACKER_CACHE_FRAMES);
				out.p[(copied + i) * 2u] = pcm_buf[slot * 2u];
				out.p[(copied + i) * 2u + 1u] = pcm_buf[slot * 2u + 1u];
			}
			copied += n;
			continue;
		}

		const uint64_t rem = end - at;
		const size_t wanted = (size_t)(rem < DF_TRACKER_SNAPSHOT_FRAMES ? rem : DF_TRACKER_SNAPSHOT_FRAMES);
		const size_t got = openmpt_module_read_interleaved_float_stereo(render->mod, DF_TRACKER_SAMPLE_RATE, wanted,
		                                                                out.p + copied * 2u);
		if (got == 0)
		{
			break;
		}

		for (size_t i = 0; i < got; ++i)
		{
			const size_t slot = (size_t)((at + (uint64_t)i) % DF_TRACKER_CACHE_FRAMES);
			pcm_buf[slot * 2u] = out.p[(copied + i) * 2u];
			pcm_buf[slot * 2u + 1u] = out.p[(copied + i) * 2u + 1u];
		}

		render->next_sample += got;
		const uint64_t min_start = render->next_sample > DF_TRACKER_CACHE_FRAMES
		                               ? render->next_sample - DF_TRACKER_CACHE_FRAMES
		                               : 0u;
		if (min_start > render->cache_start)
		{
			render->cache_start = min_start;
		}
		publish_frame(render, at, render->next_sample);
		copied += got;
	}

	sys_mutex_unlock_exclusive(&render->render_mutex);
	return copied;
}

bool df_tracker_tune_render_frame_at(df_tracker_tune_render* render, double seconds, df_tracker_frame_state* out)
{
	if (render == NULL || out == NULL || !isfinite(seconds) || seconds < 0.0)
	{
		return false;
	}

	const uint64_t sample = (uint64_t)(seconds * (double)DF_TRACKER_SAMPLE_RATE);
	sys_mutex_lock_shared(&render->data_mutex);

	if (render->frames.count == 0)
	{
		sys_mutex_unlock_shared(&render->data_mutex);
		return false;
	}

	size_t lo = 0;
	size_t hi = render->frames.count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2u;
		const tracker_snapshot* s = (const tracker_snapshot*)df_array_at(&render->frames, mid);
		if (s->first <= sample)
		{
			lo = mid + 1u;
		}
		else
		{
			hi = mid;
		}
	}

	if (lo == 0)
	{
		sys_mutex_unlock_shared(&render->data_mutex);
		return false;
	}

	const size_t at_idx = lo - 1u;
	const tracker_snapshot* at = (const tracker_snapshot*)df_array_at(&render->frames, at_idx);
	if (sample >= at->end)
	{
		sys_mutex_unlock_shared(&render->data_mutex);
		return false;
	}

	if (df_tracker_frame_state_copy(out, &at->state) != DD_OK)
	{
		sys_mutex_unlock_shared(&render->data_mutex);
		return false;
	}

	size_t start_idx = at_idx;
	while (start_idx > 0)
	{
		const tracker_snapshot* prev = (const tracker_snapshot*)df_array_at(&render->frames, start_idx - 1u);
		if (prev->state.order != at->state.order || prev->state.row != at->state.row)
		{
			break;
		}
		--start_idx;
	}

	size_t stop_idx = lo;
	while (stop_idx < render->frames.count)
	{
		const tracker_snapshot* nxt = (const tracker_snapshot*)df_array_at(&render->frames, stop_idx);
		if (nxt->state.order != at->state.order || nxt->state.row != at->state.row)
		{
			break;
		}
		++stop_idx;
	}

	const tracker_snapshot* start_snap = (const tracker_snapshot*)df_array_at(&render->frames, start_idx);
	const double row_start = (double)start_snap->first;
	double row_samples = 0.0;
	if (stop_idx < render->frames.count)
	{
		const tracker_snapshot* stop_snap = (const tracker_snapshot*)df_array_at(&render->frames, stop_idx);
		row_samples = (double)stop_snap->first - row_start;
	}
	else if (out->tempo > 0.0)
	{
		row_samples = (double)out->speed * 2.5 / out->tempo * (double)DF_TRACKER_SAMPLE_RATE;
	}

	out->row_progress = row_samples > 0.0 ? df_clamp_f64(((double)sample - row_start) / row_samples, 0.0, 1.0) : 0.0;

	sys_mutex_unlock_shared(&render->data_mutex);
	return true;
}

static void tracker_add_kv(df_metadata_kv_list* kv, const char* key, dd_string val)
{
	if (val.len == 0)
	{
		return;
	}
	df_metadata_kv row = {0};
	row.key = df_cs(key);
	row.value = val;
	(void)df_metadata_kv_list_add(kv, &row);
}

static void set_tracker_metadata(df_av_media_info* info, dd_string title, dd_string artist, dd_string tracker,
                                 dd_string message, dd_string date, dd_string type)
{
	if (title.len == 0 && artist.len == 0 && tracker.len == 0 && message.len == 0 && date.len == 0 && type.len == 0)
	{
		return;
	}
	df_metadata_block* blk = (df_metadata_block*)df_array_push(&info->metadata);
	if (blk == NULL)
	{
		return;
	}
	df_metadata_block_init(blk, DF_METADATA_FFMPEG);
	tracker_add_kv(&blk->values, "title", title);
	tracker_add_kv(&blk->values, "artist", artist);
	tracker_add_kv(&blk->values, "encoder", tracker);
	tracker_add_kv(&blk->values, "comment", message);
	tracker_add_kv(&blk->values, "date", date);
	tracker_add_kv(&blk->values, "format", type);
	blk->parsed = true;
}

void df_tracker_tune_render_describe(df_tracker_tune_render* render, df_av_media_info* info)
{
	if (render == NULL || info == NULL)
	{
		return;
	}
	const df_tracker_tune_details* d = df_tracker_tune_render_details(render);
	if (d == NULL)
	{
		return;
	}

	info->audio_codec = df_intern(d->type);
	info->bitrate = 0;
	set_tracker_metadata(info, d->title, d->artist, d->tracker, d->message, d->date, d->type);

	for (size_t i = 0; i < info->streams.count; ++i)
	{
		df_av_stream_info* st = (df_av_stream_info*)df_array_at(&info->streams, i);
		if (st->type == DF_AV_STREAM_AUDIO)
		{
			st->codec = info->audio_codec;
		}
	}

	df_tracker_tune_details_release(d);
}

/* ---- PCM stream adapter -------------------------------------------------------------------------------------- */

static bool tracker_pcm_load(void* ctx)
{
	return df_tracker_tune_render_load((df_tracker_tune_render*)ctx);
}

static df_rendered_audio_format tracker_pcm_format(const void* ctx)
{
	return df_tracker_tune_render_format((const df_tracker_tune_render*)ctx);
}

static uint64_t tracker_pcm_sample_count(void* ctx)
{
	return df_tracker_tune_render_sample_count(ctx);
}

static size_t tracker_pcm_read(void* ctx, uint64_t first, dd_slice_u8 out)
{
	return df_tracker_tune_render_read((df_tracker_tune_render*)ctx, first,
	                                   dd_slice_f32_make((float*)(void*)out.p, out.len / sizeof(float)));
}

static dd_string tracker_pcm_path(const void* ctx)
{
	return df_tracker_tune_render_path((const df_tracker_tune_render*)ctx);
}

static void tracker_pcm_describe(void* ctx, df_av_media_info* info)
{
	df_tracker_tune_render_describe(ctx, info);
}

static void tracker_pcm_release(void* ctx)
{
	df_tracker_tune_render_release((const df_tracker_tune_render*)ctx);
}

df_rendered_audio_stream* df_open_tracker_audio_stream(df_tracker_tune_render* render)
{
	if (render == NULL)
	{
		return NULL;
	}

	df_pcm_render_ops ops;
	memset(&ops, 0, sizeof(ops));
	ops.load = tracker_pcm_load;
	ops.format = tracker_pcm_format;
	ops.sample_count = tracker_pcm_sample_count;
	ops.read = tracker_pcm_read;
	ops.path = tracker_pcm_path;
	ops.describe = tracker_pcm_describe;
	ops.release = tracker_pcm_release;

	(void)df_tracker_tune_render_retain(render);
	df_rendered_audio_stream* stream = df_rendered_audio_stream_create(&ops, render, DF_PCM_SAMPLE_F32);
	if (stream == NULL)
	{
		df_tracker_tune_render_release(render);
	}
	return stream;
}
