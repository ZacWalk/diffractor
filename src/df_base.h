// This file is part of the Diffractor photo and video organizer
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the vocabulary every Diffractor module shares, over dd.h's and libdesktop's base: the application's
// allocator, the limits of fixed buffers, text copied into them, interned strings, growable arrays, a hash table of
// 64-bit keys, immutable blocks shared between threads and the slots that publish them, decoded pictures, cancellation
// by generation, and the log. Nothing here knows of the application's modules, so every module and every test may
// include it. The design these serve is the port guide's section 3: one static state, records instead of objects,
// nothing allocated per item or string, shared data immutable and freed whole.

#ifndef DF_BASE_H
#define DF_BASE_H

#include "libdesktop/base.h"
#include "libdesktop/text/strings.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* ---- Limits of fixed buffers --------------------------------------------------------------------------------- */

enum
{
	/* A path held in a fixed buffer, its terminating zero included. A longer path is refused with DD_TOO_LARGE where a
	   fixed buffer must hold it, and is never cut short (df_path_copy); paths kept in records are interned. */
	DF_PATH_CAP = 4096,
	/* The longest text the intern pool keeps, which holds what it is given for the whole run: above the longest path any
	   system names (Windows' 32,767 UTF-16 units, under 96 KB of UTF-8). Only text from outside the program - a file's
	   metadata - is longer, and it is refused (df_intern_checked). */
	DF_INTERN_MAX = 128 * 1024,
	DF_INTERN_ALIGN = 4,
	/* A file or folder name in a fixed buffer, with its terminator: 255 UTF-16 units take at most 765 bytes. */
	DF_NAME_CAP = 1024,
	/* A line a view shows - a label, a status, a tooltip, a menu row - with its terminator. */
	DF_LINE_CAP = 1024,
	/* A short text: a version, a language, a monitor's id. */
	DF_SHORT_TEXT_CAP = 256,
	DF_TAGS_TEXT_CAP = 4096,
	DF_MESSAGE_TEXT_CAP = 4096,
	/* A message of several lines - an error, a dialog's text, a description - with its terminator. */
	DF_MESSAGE_CAP = 8192
};

/* ---- The allocator ------------------------------------------------------------------------------------------- */

/* The allocator everything the application keeps comes from: sys's heap (sys_heap_allocator()), or what a test
   installed with df_alloc_use. Any thread. What a block records as its allocator is what it goes back to, so a block
   made under one allocator is freed to it even after another is installed. */
const dd_allocator* df_alloc(void);

/* Installs alloc - a test's tally - as df_alloc's answer; null puts sys's heap back. The test runner calls it around each
   test, on the thread that runs it, while no worker of the application runs. */
void df_alloc_use(const dd_allocator* alloc);

/* sys's heap, always: for what lives as long as the process whatever test is running - the interned strings, the
   process-wide caches - and so is never counted against a test's tally. */
const dd_allocator* df_alloc_process(void);

/* What a large consumer's heap is counted as, for the memory rows of the performance summary (app_perf.h). A block
   nobody tags is still in sys's totals, where the summary shows it as Other. */
typedef enum df_memory_tag
{
	DF_MEMORY_INDEX,         /* the index's folders and the metadata of their files */
	DF_MEMORY_INDEX_SUMMARY, /* what is worked out from the index: histograms, tags, words, people */
	DF_MEMORY_LOCATIONS,     /* the gazetteer's tables; its text is a mapped file, not heap */
	DF_MEMORY_FACES,         /* the face store, its people and overview */
	DF_MEMORY_FACE_NETWORKS, /* the detector's and the recogniser's layers */
	DF_MEMORY_SIDEBAR,       /* the sidebar's rows */
	DF_MEMORY_PICTURES,      /* decoded and encoded pictures, thumbnails among them */
	DF_MEMORY_PLATFORM,      /* libdesktop's: windows, text, glyphs, textures' pixels */
	DF_MEMORY_TAG_COUNT
} df_memory_tag;

typedef struct df_memory_usage
{
	uint64_t live_bytes;
	uint64_t live_blocks;
	uint64_t peak_bytes; /* the most live_bytes has been */
} df_memory_usage;

/* df_alloc(), counted as tag's: sys's heap behind a counter, or a test's tally uncounted while one is installed. Any
   thread. A block goes back through the allocator that made it, as every block does, or the count drifts. */
const dd_allocator* df_alloc_for(df_memory_tag tag);

/* df_alloc_process(), counted as tag's. */
const dd_allocator* df_alloc_process_for(df_memory_tag tag);

/* What tag holds now. Any thread; the three numbers are read one after another. */
df_memory_usage df_memory_usage_now(df_memory_tag tag);

/* The summary's name for tag. */
dd_string df_memory_tag_name(df_memory_tag tag);

/* ---- Text in fixed buffers ----------------------------------------------------------------------------------- */

/* Copies text into out, cut at a UTF-8 character's boundary where it does not fit, followed by a zero, and returns the
   copy as a view of out (without the zero). out must hold at least the zero; text may not overlap out. A view's char
   buffer is passed as dd_slice_of(buf, sizeof buf). For text that is read: a path cut short names another file, so a
   path is copied with df_path_copy, which refuses instead. */
dd_string df_text_copy(dd_slice_u8 out, dd_string text);

/* Appends text to the zero-terminated text already in out, cut as df_text_copy cuts, and returns the whole text. */
dd_string df_text_append(dd_slice_u8 out, dd_string text);

/* The text in a zero-terminated char buffer of capacity cap bytes: up to its first zero, or all of it if it has none. */
dd_string df_text_of(dd_view_u8 buffer);

/* Whether a and b are the same text, ignoring case as libdesktop's txt_icmp does. */
bool df_text_ieq(dd_string a, dd_string b);

/* Splits into storage, or into scratch when storage cannot hold every part. On failure out is empty. */
dd_status df_text_split_grow(dd_string text, bool quotes, txt_str_separator_fn separator, dd_slice_string storage,
                             dd_arena* scratch, dd_view_string* out);

/* ---- Interned strings ---------------------------------------------------------------------------------------- */

/* The one copy of s kept for the process, in *out: equal text interns to the same bytes, which stay valid and unchanged
   until df_intern_shutdown, followed by a zero byte. Case is kept: "A" and "a" intern apart. Any thread; it takes a
   short lock. The empty string answers the empty string. DD_TOO_LARGE for text longer than DF_INTERN_MAX and
   DD_NO_MEMORY where the pool's memory is refused, *out empty for both. The pool's memory comes from
   df_alloc_process. */
dd_status df_intern_checked(dd_string s, dd_string* out);

/* df_intern_checked's answer, for the text the program keeps as names and paths. Where the pool's memory is refused the
   program stops: an empty answer for text that is not empty names something else - a folder for its file, a relative
   path for an absolute one - and a move or a delete aimed by it would reach the wrong file. Text longer than
   DF_INTERN_MAX, which only a file's metadata reaches, answers empty, logged once. */
dd_string df_intern(dd_string s);

/* An interned string held in 32 bits: its place in the pool, for a record kept in number. It is text's stored form
   only; code reads and passes the dd_string df_interned_text answers. A zeroed one is the empty string, and two are
   equal exactly where their text is, case included. It means nothing in another run, so it is never written to disk.
   Text to show is translated as it is shown, but a translation may be interned as any text may. */
typedef struct df_interned
{
	uint32_t at;
} df_interned;

/* The interned form of s, which need not be interned already. It fails as df_intern fails. Any thread; it takes a short
   lock. */
df_interned df_interned_of(dd_string s);

/* The text of s, followed by a zero byte: the bytes df_intern answers for it. Any thread, without a lock. It starts at
   a multiple of DF_INTERN_ALIGN, so a record whose bytes were interned is read in place. */
dd_string df_interned_text(df_interned s);

static inline df_interned df_interned_empty(void)
{
	const df_interned none = {0};
	return none;
}

static inline bool df_interned_is_empty(df_interned s)
{
	return s.at == 0;
}

static inline bool df_interned_eq(df_interned a, df_interned b)
{
	return a.at == b.at;
}

/* Whether s lies in the pool (it was answered by df_intern): such a string may be kept without a copy. */
bool df_is_interned(dd_string s);

/* The bytes the pool holds, for the performance summary. */
uint64_t df_intern_bytes(void);

/* Frees the pool, once no thread holds an interned string: at the very end of the run. */
void df_intern_shutdown(void);

/* ---- Growable arrays ----------------------------------------------------------------------------------------- */

/* count records of stride bytes each, in one allocation that grows by doubling. Records move when it grows: a pointer
   into the array is good until the next push, insert, append or reserve. A record is plain data - copied with memcpy,
   never pointing into its own array. Freed whole with df_array_free. One thread at a time.

   generation names the allocation: a new one, unique in the process, each time the records move to new memory, and 0
   once they are freed, so a binding tagged with it (df_array_tag) is refused or stopped instead of read after either. */
typedef struct df_array
{
	uint8_t* p; /* the records: cast an element to the record type, or use df_array_at */
	size_t count;
	size_t capacity;           /* records the allocation holds */
	size_t stride;             /* each record's bytes, fixed by df_array_init */
	const dd_allocator* alloc; /* where p came from: df_alloc() at its first allocation */
	uint32_t generation;       /* the allocation's: never 0 while p is set */
} df_array;

/* An empty array of records of stride bytes (stride > 0). Allocates nothing; a zeroed df_array is not ready until
   this is called, as its stride is 0. */
void df_array_init(df_array* a, size_t stride);

/* Makes room for at least capacity records: an empty array's first room is what is asked for, and later room doubles. DD_NO_MEMORY, the array unchanged, when refused; DD_TOO_LARGE when the
   bytes overflow. */
dd_status df_array_reserve(df_array* a, size_t capacity);

/* A new record at the end, zeroed: null when its memory is refused, the array unchanged. */
void* df_array_push(df_array* a);

/* A new zeroed record at index (0 to count): the records from index on move up one. Null when refused. */
void* df_array_insert(df_array* a, size_t index);

/* Appends records.len / stride records copied from records (records.len a multiple of stride, not inside the array).
   DD_NO_MEMORY when refused, the array unchanged. */
dd_status df_array_append(df_array* a, dd_view_u8 records);

/* Record index (below count): stops the program otherwise. */
void* df_array_at(const df_array* a, size_t index);

/* The last record, or null for an empty array. */
void* df_array_last(const df_array* a);

/* Removes record index, moving those after it down one. */
void df_array_remove(df_array* a, size_t index);

/* Removes count records from index on. */
void df_array_remove_range(df_array* a, size_t index, size_t count);

/* count 0, the memory kept for reuse. */
void df_array_clear(df_array* a);

/* Frees the records' memory: the array is empty again, its stride kept. */
void df_array_free(df_array* a);

/* Makes dst a copy of src's records (dst's stride must equal src's). DD_NO_MEMORY when refused, dst unchanged. */
dd_status df_array_copy(df_array* dst, const df_array* src);

/* The records as bytes, for a copy or a hash. */
dd_view_u8 df_array_bytes(const df_array* a);

/* Sorts the records with cmp, which answers negative, 0 or positive as memcmp does for two records it is given. The
   sort is stable: equal records keep their order. ctx is passed to cmp. Scratch comes from df_alloc(); DD_NO_MEMORY,
   the order unchanged, when it is refused. */
typedef int32_t df_compare_fn(void* ctx, const void* a, const void* b);
dd_status df_array_sort(df_array* a, df_compare_fn* cmp, void* ctx);

/* Sorts count uint32_t indexes in order as cmp orders the records they name in records (stride bytes each): the sort
   behind a view's order array. Stable. Scratch from df_alloc(); DD_NO_MEMORY, the indexes unchanged, when refused. */
dd_status df_sort_indexes(dd_slice_u32 order, dd_view_u8 records, size_t stride, df_compare_fn* cmp, void* ctx);

/* ---- A hash table of 64-bit keys ----------------------------------------------------------------------------- */

/* Open addressing from a non-zero 64-bit key to a 64-bit value - typically an index into a df_array. Key 0 marks an
   empty slot and may not be stored. Grows as it fills; freed whole. One thread at a time. */
typedef struct df_hash_slot
{
	uint64_t key;
	uint64_t value;
} df_hash_slot;

typedef struct df_hash
{
	df_hash_slot* slots; /* capacity slots, a power of two */
	size_t capacity;
	size_t count;
	const dd_allocator* alloc;
} df_hash;

void df_hash_init(df_hash* h);
/* Whether key is stored, and its value in *value (which may be null). */
bool df_hash_get(const df_hash* h, uint64_t key, uint64_t* value);
/* Stores value for key (key != 0), replacing what key had. DD_NO_MEMORY, the table unchanged, when refused. */
dd_status df_hash_put(df_hash* h, uint64_t key, uint64_t value);
/* Removes key; whether it was stored. */
bool df_hash_remove(df_hash* h, uint64_t key);
/* Steps through every stored key: *cursor starts at 0; false once all have been given. The table may not change
   between steps. */
bool df_hash_next(const df_hash* h, size_t* cursor, uint64_t* key, uint64_t* value);
void df_hash_clear(df_hash* h);
void df_hash_free(df_hash* h);

/* FNV-1a over bytes, folded so that it is never 0: a key for df_hash. */
uint64_t df_hash_bytes(dd_view_u8 bytes);
uint64_t df_hash_string(dd_string s);
/* The same over s with its letters lower-cased as txt_icmp compares them: equal for text that differs only in case. */
uint64_t df_hash_string_nocase(dd_string s);
/* Combines two hashes into one, never 0. */
uint64_t df_hash_combine(uint64_t a, uint64_t b);

/* ---- Immutable blocks shared between threads ----------------------------------------------------------------- */

/* What C++ passed as std::shared_ptr<const T> from thread to thread: one allocation whose first member is this header,
   filled once by its maker and never written after it is shared, retained by each holder and freed whole by the last
   release. kind is the maker's tag, a df_shared_kind below, that a reader checks before it casts. */
typedef struct df_shared df_shared;

/* Called by the last release, before the block is freed, to release what the block holds of others' - shared blocks it
   retained, textures. Null: nothing. */
typedef void df_shared_release_fn(df_shared* s);

struct df_shared
{
	uint32_t refs;             /* read and written atomically */
	uint32_t kind;             /* a df_shared_kind */
	size_t size;               /* the allocation's bytes, for the sized free */
	const dd_allocator* alloc; /* where it came from */
	df_shared_release_fn* release;
	df_shared* deferred_next; /* the next block waiting for the UI thread's release, while this one waits for it */
};

/* Every kind of shared block, one value each, so a reader's check of kind tells any two apart. They are listed here
   together, each beside the header or file that makes it, because kinds numbered module by module collided. */
typedef enum df_shared_kind
{
	DF_SHARED_NONE = 0, /* no block's: a zeroed header */
	DF_SHARED_IMAGE,    /* df_image */
	DF_SHARED_BYTES,    /* df_bytes */
	/* files.h, files.c */
	DF_SHARED_ENCODED_IMAGE,
	DF_SHARED_GROUP_NAME_SNAPSHOT,
	/* av_format.h, av_player.h, av_sid.h, av_tracker.h */
	DF_SHARED_CHANNEL_LAYOUT,
	DF_SHARED_TONE_MAP_LUT,
	DF_SHARED_AV_PACKET,
	DF_SHARED_AV_FRAME,
	DF_SHARED_AV_KEY_FRAME_CODEC,
	DF_SHARED_AV_SESSION,
	DF_SHARED_AV_INFO_SNAPSHOT,
	DF_SHARED_AV_SUBTITLE_SNAPSHOT,
	DF_SHARED_SID_RENDER,
	DF_SHARED_TRACKER_DETAILS,
	DF_SHARED_TRACKER_PATTERN,
	DF_SHARED_TRACKER_RENDER,
	/* model.h, model_display.h, model_bulk_change.h, model_selection.c */
	DF_SHARED_TEXTURE_STATE,
	DF_SHARED_DISPLAY_STATE,
	DF_SHARED_METADATA_EDITS,
	DF_SHARED_BULK_CHANGE,
	DF_SHARED_VISITS_WORK,
	/* model_items.h, model_index.h, model_index_summary.h, model_related.h, model_search_index.h, model_explore.h,
	   model_visits.h */
	DF_SHARED_INDEX_FOLDER,
	DF_SHARED_INDEX_PROGRESS_SNAPSHOT,
	DF_SHARED_FOLDER_SET,
	DF_SHARED_INDEX_HISTOGRAMS,
	DF_SHARED_INDEX_METADATA_SUMMARY,
	DF_SHARED_INDEX_FOLDER_LIST,
	DF_SHARED_ON_THIS_DAY_EXCLUSIONS,
	DF_SHARED_SEARCH_INDEX,
	DF_SHARED_PACKED_SEARCH,
	DF_SHARED_EXPLORE_MODEL,
	DF_SHARED_VISIT_TIMELINE,
	/* model_faces_book.h, model_faces_groups.h, model_faces_search.h and .c, view_faces.h */
	DF_SHARED_FACE_ROSTER,
	DF_SHARED_FACE_OVERVIEW,
	DF_SHARED_FACE_STORE,
	DF_SHARED_FACE_PICTURES,
	DF_SHARED_FACES_PARALLEL_PASS,
	DF_SHARED_FACES_VIEW_MODEL,
	/* app_command_status.h, view_list.h, app_search.c, app_record.c, app_tutorial.c, view_movie.c, ui_map_common.h */
	DF_SHARED_COMMAND_STATUS,
	DF_SHARED_VIEW_COMMAND_STATUS,
	DF_SHARED_DEST_LIVENESS,
	DF_SHARED_FRAME_REQUEST,
	DF_SHARED_TUTORIAL_LOAD_GUARD,
	DF_SHARED_MOVIE_RENDER_CONTROL,
	DF_SHARED_MAP_TILE_ENTRY,
	DF_SHARED_MAP_TILE_LIVENESS,
	DF_SHARED_MAP_TILE_DOWNLOADS,
	DF_SHARED_MAP_MARKER_SNAPSHOT,
	DF_SHARED_KIND_COUNT
} df_shared_kind;

/* A zeroed block of size bytes (at least sizeof(df_shared)) from df_alloc(), its header filled and refs 1: the caller
   holds the one reference. Null when refused. A kind that is a large consumer's comes from df_alloc_for instead. */
df_shared* df_shared_alloc(size_t size, df_shared_kind kind, df_shared_release_fn* release);
df_shared* df_shared_alloc_in(const dd_allocator* alloc, size_t size, df_shared_kind kind,
                              df_shared_release_fn* release);

/* Takes another reference to s and answers it; null passes through. Any thread. The block's data stays read-only to
   every holder: only its count changes, which is why retain and release take it const. Retaining or releasing what is
   not a live block - one already freed, or never made by df_shared_alloc - fails a check rather than corrupting
   memory, as far as its header can tell. */
const df_shared* df_shared_retain(const df_shared* s);

/* Gives back a reference; the last frees the block (after its release function). Null is ignored. Any thread. The last
   release of a DF_SHARED_TEXTURE_STATE or DF_SHARED_DISPLAY_STATE, whose release functions remove the state's textures
   from the window's table, which only the UI thread may change, is handed to the UI thread when another thread makes it
   (df_shared_set_ui_release_hooks). Where no UI thread runs, the release runs where it is made and only forgets the
   textures, which the table gives back when it is destroyed (df_ui_textures). */
void df_shared_release(const df_shared* s);

/* How df_shared_release hands a last release to the UI thread. must_defer answers whether the calling thread must hand
   it on - it is not the UI thread, and one runs; wake asks the UI thread to call df_shared_release_deferred soon, false
   when it cannot, and the block then waits for the next call. Both run on the releasing thread, holding no lock. */
typedef struct df_shared_ui_release_hooks
{
	bool (*must_defer)(void);
	bool (*wake)(void);
} df_shared_ui_release_hooks;

/* Installs hooks (which must outlive their use), or with null removes them: every release then runs where it is made.
   The application's are installed while its threads run (df_async_start to df_async_stop). */
void df_shared_set_ui_release_hooks(const df_shared_ui_release_hooks* hooks);

/* Runs the release functions handed to the UI thread, in the order they were handed, and frees their blocks; answers how
   many. The UI thread: when woken, and at the end once no other thread runs. */
size_t df_shared_release_deferred(void);

/* A place one shared block is published in and replaced while others read it - what C++'s
   std::atomic<std::shared_ptr<T>> was. A zeroed slot is empty. */
typedef struct df_shared_slot
{
	uintptr_t p; /* the block, read and written under the slot's lock */
} df_shared_slot;

/* The block the slot holds, retained for the caller, or null. Any thread. */
const df_shared* df_shared_slot_load(df_shared_slot* slot);

/* Puts s (retained for the slot; may be null) in the slot and releases what it held. Any thread. */
void df_shared_slot_store(df_shared_slot* slot, const df_shared* s);

/* Puts desired in the slot only while it holds expected (both may be null); whether it did. desired is retained for the
   slot and expected released when it is replaced. Any thread. */
bool df_shared_slot_replace(df_shared_slot* slot, const df_shared* expected, const df_shared* desired);

/* Bytes shared between threads: a blob read from a file, an encoded thumbnail. The bytes follow the header. */
typedef struct df_bytes
{
	df_shared shared; /* kind DF_SHARED_BYTES */
	size_t len;
	/* len bytes follow */
} df_bytes;

/* A shared block holding a copy of bytes, refs 1; null when refused. */
const df_bytes* df_bytes_make(dd_view_u8 bytes);
dd_view_u8 df_bytes_view(const df_bytes* b);
void df_bytes_release(const df_bytes* b);

/* ---- Decoded pictures ---------------------------------------------------------------------------------------- */

/* Immutable once shared. A video surface has dimensions and format but no inline pixels: read via df_image_view. */
typedef struct df_image
{
	df_shared shared; /* kind DF_SHARED_IMAGE */
	struct pf_video_surface* video;
	dd_image_slice pixels;
	dd_orientation orientation; /* how the stored pixels are shown */
	dd_yuv_matrix matrix;
	dd_chroma_siting siting;
	bool limited_range;
	uint8_t reserved[3];
	uint64_t timestamp; /* the maker's: a source's modified time, a video frame's time; 0: none */
} df_image;

/* A picture of width by height pixels of format (BGRA8 unless the maker needs another), its pixels zeroed, refs 1, the
   stride dd_image_layout's. Null when refused or the size is not representable. */
df_image* df_image_create(dd_pixel_format format, int32_t width, int32_t height);

/* Takes ownership of video, even on failure. */
df_image* df_image_from_video(struct pf_video_surface* video, int32_t width, int32_t height);

/* A copy of view's pixels in a new picture, refs 1; null when refused. */
df_image* df_image_copy(dd_image_view view);

/* The picture's pixels to read, with its orientation. */
dd_image_view df_image_view(const df_image* image);

const df_image* df_image_retain(const df_image* image);
void df_image_release(const df_image* image);

/* ---- Cancellation by generation ------------------------------------------------------------------------------ */

/* What C++'s core::cancel_token was: work records the generation it began under; a newer begin cancels it. The
   counter is read and written atomically, so a worker may check it while the UI thread begins anew. */
typedef struct df_cancel
{
	uint32_t generation;
} df_cancel;

/* Cancels what began before and answers the new generation, which work started now carries. Any thread. */
uint32_t df_cancel_begin(df_cancel* c);
/* The generation now. Any thread. */
uint32_t df_cancel_current(const df_cancel* c);
/* Whether work that began under generation has been cancelled since. Any thread. */
bool df_cancelled(const df_cancel* c, uint32_t generation);

/* ---- The log ------------------------------------------------------------------------------------------------- */

/* A line in the application's log (pf_log()), under context - the function or the subject, as the C++'s
   df::log(__FUNCTION__, ...) gave. Any thread. Nothing outside a run. */
void df_log(dd_string context, dd_string message);

/* The same, written once for each distinct context and message (SYS_LOG_ONCE). */
void df_log_once(dd_string context, dd_string message);

/* The empty string and the empty bytes: what a zeroed dd_string or dd_view_u8 holds. */
static inline dd_string df_string_empty(void)
{
	return dd_string_make(NULL, 0);
}

static inline dd_view_u8 df_bytes_empty(void)
{
	return dd_view_u8_make(NULL, 0);
}

/* A C string as a dd_string: shorthand for the log's literals - df_log(df_cs("index"), df_cs("ready")). */
static inline dd_string df_cs(const char* s)
{
	return dd_string_cstr(s);
}

/* ---- Small numeric helpers ----------------------------------------------------------------------------------- */

static inline int32_t df_clamp_i32(int32_t v, int32_t lo, int32_t hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

static inline double df_clamp_f64(double v, double lo, double hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

static inline float df_clamp_f32(float v, float lo, float hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

static inline int32_t df_min_i32(int32_t a, int32_t b)
{
	return a < b ? a : b;
}

static inline int32_t df_max_i32(int32_t a, int32_t b)
{
	return a > b ? a : b;
}

static inline size_t df_min_size(size_t a, size_t b)
{
	return a < b ? a : b;
}

static inline size_t df_max_size(size_t a, size_t b)
{
	return a > b ? a : b;
}

/* C++'s core::mul_div: value * numerator / denominator in 64 bits, rounded to nearest; 0 for a zero denominator. */
int64_t df_mul_div(int64_t value, int64_t numerator, int64_t denominator);

/* Milliseconds on the monotonic clock (sys_monotonic_ns / 1e6): what C++'s platform::tick_count and now_ms gave. */
uint64_t df_now_ms(void);

/* A read-only view of sizes or indices. */
typedef struct df_view_size
{
	const size_t* p;
	size_t len;
} df_view_size;

/* ---- Paths -------------------------------------------------------------------------------------------- */

/* The separator the system's paths use: '\\' on Windows, '/' elsewhere. */
uint8_t df_path_separator(void);

/* folder and name joined into out with the system's separator - none added where folder already ends in one;
   name alone for an empty folder - and terminated. Empty for an empty name, which would name the folder, and when out
   cannot hold them and the terminator. */
dd_string df_path_combine(dd_string folder, dd_string name, dd_slice_u8 out);

/* Copies path into out whole, followed by a zero, and returns the copy as a view of out. Where it does not fit, out
   holds the empty string and the answer is empty, as a path cut short names another file or folder. out must hold at
   least the zero; path may not overlap out. */
dd_string df_path_copy(dd_slice_u8 out, dd_string path);

/* Appends text to the zero-terminated path already in out, whole, and returns the whole path. Where the result does not
   fit, out holds the empty string and the answer is empty, as df_path_copy refuses. */
dd_string df_path_append(dd_slice_u8 out, dd_string text);

/* A path's last name without its extension: "C:\\a\\b.jpg" -> "b", ".profile" -> ".profile". A view into path. */
dd_string df_path_stem(dd_string path);

/* Whether path names a folder, or a file: a symbolic link or junction is answered by what it reaches, as the user means a
   linked folder. False for a missing path or a dangling link. */
bool df_path_is_folder(dd_string path);
bool df_path_is_file(dd_string path);

/* Where a data file of the program's is: beside the program where it is there - a portable install's, or a developer's
   build - else in the application's data folder, whether it is there or not. The data folder is the system's, which a
   profile folder (-profile) does not replace. Empty when neither folder is known or out cannot hold the path. Any
   thread. */
dd_string df_probe_data_file(dd_string name, dd_slice_u8 out);

/* ---- Geometry in doubles --------------------------------------------------------------------------------- */

typedef struct df_pointd
{
	double x;
	double y;
} df_pointd;

typedef struct df_sized
{
	double width;
	double height;
} df_sized;

typedef struct df_rectd
{
	double x;
	double y;
	double width;
	double height;
} df_rectd;

#endif
