/* dd.h - the definitions the workspace's libraries share.
   Copyright 2026  Zac Walker
   SPDX-License-Identifier: MPL-2.0

   Its master is in the dd repository; every repository vendors an identical
   copy at include/dd.h, and its dd-h test fails when the copy differs from a
   sibling dd checkout. Change it here first, increment DD_H, and copy it out.

   What is here: views and slices of memory, text, refs and spans into packed
   blocks, the allocator the application provides, where a packed result goes,
   the one status and its error, pictures, files read and written by position,
   work spread over threads, and progress. Beside the types, the mechanisms
   every library shares over them - checked arithmetic, the arena, the packer,
   the block resolvers and the bounded reader and writer - as static inline
   functions that make no system call and take memory only from the allocator a
   caller passes. Nothing here calls malloc.

   C17 that also compiles as C++. */

#ifndef DD_H
#define DD_H 4

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Under AddressSanitizer an arena poisons what it has not handed out
 * (dd_arena_poison). */
#if defined(__SANITIZE_ADDRESS__)
#include <sanitizer/asan_interface.h>
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#include <sanitizer/asan_interface.h>
#endif
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Views and slices
 * ---------------------------------------------------------------------------------------
 */

/* A pointer and its length, always together; the pointer is null only when the
   length is 0. A view is read-only and a slice writable: C cannot say "the same
   struct, read-only", so they are two types. Lengths count elements. */
typedef struct dd_view_u8 {
  const uint8_t *p;
  size_t len;
} dd_view_u8;

typedef struct dd_slice_u8 {
  uint8_t *p;
  size_t len;
} dd_slice_u8;

typedef struct dd_view_u16 {
  const uint16_t *p;
  size_t len;
} dd_view_u16;

typedef struct dd_slice_u16 {
  uint16_t *p;
  size_t len;
} dd_slice_u16;

typedef struct dd_view_i16 {
  const int16_t *p;
  size_t len;
} dd_view_i16;

typedef struct dd_slice_i16 {
  int16_t *p;
  size_t len;
} dd_slice_i16;

typedef struct dd_view_u32 {
  const uint32_t *p;
  size_t len;
} dd_view_u32;

typedef struct dd_slice_u32 {
  uint32_t *p;
  size_t len;
} dd_slice_u32;

typedef struct dd_view_i32 {
  const int32_t *p;
  size_t len;
} dd_view_i32;

typedef struct dd_slice_i32 {
  int32_t *p;
  size_t len;
} dd_slice_i32;

typedef struct dd_view_u64 {
  const uint64_t *p;
  size_t len;
} dd_view_u64;

typedef struct dd_slice_u64 {
  uint64_t *p;
  size_t len;
} dd_slice_u64;

typedef struct dd_view_i64 {
  const int64_t *p;
  size_t len;
} dd_view_i64;

typedef struct dd_slice_i64 {
  int64_t *p;
  size_t len;
} dd_slice_i64;

typedef struct dd_view_f32 {
  const float *p;
  size_t len;
} dd_view_f32;

typedef struct dd_slice_f32 {
  float *p;
  size_t len;
} dd_slice_f32;

typedef struct dd_view_f64 {
  const double *p;
  size_t len;
} dd_view_f64;

typedef struct dd_slice_f64 {
  double *p;
  size_t len;
} dd_slice_f64;

static inline dd_view_u8 dd_view_u8_make(const uint8_t *p, size_t len) {
  dd_view_u8 v;
  v.p = len != 0 ? p : NULL;
  v.len = p != NULL ? len : 0;
  return v;
}

static inline dd_slice_u8 dd_slice_u8_make(uint8_t *p, size_t len) {
  dd_slice_u8 s;
  s.p = len != 0 ? p : NULL;
  s.len = p != NULL ? len : 0;
  return s;
}

/* The bytes of an object: dd_view_of(&settings, sizeof settings). */
static inline dd_view_u8 dd_view_of(const void *object, size_t size) {
  return dd_view_u8_make((const uint8_t *)object, size);
}

/* The writable bytes of an object. */
static inline dd_slice_u8 dd_slice_of(void *object, size_t size) {
  return dd_slice_u8_make((uint8_t *)object, size);
}

static inline dd_view_u8 dd_slice_u8_view(dd_slice_u8 s) {
  return dd_view_u8_make(s.p, s.len);
}

/* The same three for each element type: make normalises as dd_view_u8_make
 * does. */
static inline dd_view_u16 dd_view_u16_make(const uint16_t *p, size_t len) {
  dd_view_u16 v;
  v.p = len != 0 ? p : NULL;
  v.len = p != NULL ? len : 0;
  return v;
}

static inline dd_slice_u16 dd_slice_u16_make(uint16_t *p, size_t len) {
  dd_slice_u16 s;
  s.p = len != 0 ? p : NULL;
  s.len = p != NULL ? len : 0;
  return s;
}

static inline dd_view_u16 dd_slice_u16_view(dd_slice_u16 s) {
  return dd_view_u16_make(s.p, s.len);
}

static inline dd_view_i16 dd_view_i16_make(const int16_t *p, size_t len) {
  dd_view_i16 v;
  v.p = len != 0 ? p : NULL;
  v.len = p != NULL ? len : 0;
  return v;
}

static inline dd_slice_i16 dd_slice_i16_make(int16_t *p, size_t len) {
  dd_slice_i16 s;
  s.p = len != 0 ? p : NULL;
  s.len = p != NULL ? len : 0;
  return s;
}

static inline dd_view_i16 dd_slice_i16_view(dd_slice_i16 s) {
  return dd_view_i16_make(s.p, s.len);
}

static inline dd_view_u32 dd_view_u32_make(const uint32_t *p, size_t len) {
  dd_view_u32 v;
  v.p = len != 0 ? p : NULL;
  v.len = p != NULL ? len : 0;
  return v;
}

static inline dd_slice_u32 dd_slice_u32_make(uint32_t *p, size_t len) {
  dd_slice_u32 s;
  s.p = len != 0 ? p : NULL;
  s.len = p != NULL ? len : 0;
  return s;
}

static inline dd_view_u32 dd_slice_u32_view(dd_slice_u32 s) {
  return dd_view_u32_make(s.p, s.len);
}

static inline dd_view_i32 dd_view_i32_make(const int32_t *p, size_t len) {
  dd_view_i32 v;
  v.p = len != 0 ? p : NULL;
  v.len = p != NULL ? len : 0;
  return v;
}

static inline dd_slice_i32 dd_slice_i32_make(int32_t *p, size_t len) {
  dd_slice_i32 s;
  s.p = len != 0 ? p : NULL;
  s.len = p != NULL ? len : 0;
  return s;
}

static inline dd_view_i32 dd_slice_i32_view(dd_slice_i32 s) {
  return dd_view_i32_make(s.p, s.len);
}

static inline dd_view_u64 dd_view_u64_make(const uint64_t *p, size_t len) {
  dd_view_u64 v;
  v.p = len != 0 ? p : NULL;
  v.len = p != NULL ? len : 0;
  return v;
}

static inline dd_slice_u64 dd_slice_u64_make(uint64_t *p, size_t len) {
  dd_slice_u64 s;
  s.p = len != 0 ? p : NULL;
  s.len = p != NULL ? len : 0;
  return s;
}

static inline dd_view_u64 dd_slice_u64_view(dd_slice_u64 s) {
  return dd_view_u64_make(s.p, s.len);
}

static inline dd_view_i64 dd_view_i64_make(const int64_t *p, size_t len) {
  dd_view_i64 v;
  v.p = len != 0 ? p : NULL;
  v.len = p != NULL ? len : 0;
  return v;
}

static inline dd_slice_i64 dd_slice_i64_make(int64_t *p, size_t len) {
  dd_slice_i64 s;
  s.p = len != 0 ? p : NULL;
  s.len = p != NULL ? len : 0;
  return s;
}

static inline dd_view_i64 dd_slice_i64_view(dd_slice_i64 s) {
  return dd_view_i64_make(s.p, s.len);
}

static inline dd_view_f32 dd_view_f32_make(const float *p, size_t len) {
  dd_view_f32 v;
  v.p = len != 0 ? p : NULL;
  v.len = p != NULL ? len : 0;
  return v;
}

static inline dd_slice_f32 dd_slice_f32_make(float *p, size_t len) {
  dd_slice_f32 s;
  s.p = len != 0 ? p : NULL;
  s.len = p != NULL ? len : 0;
  return s;
}

static inline dd_view_f32 dd_slice_f32_view(dd_slice_f32 s) {
  return dd_view_f32_make(s.p, s.len);
}

static inline dd_view_f64 dd_view_f64_make(const double *p, size_t len) {
  dd_view_f64 v;
  v.p = len != 0 ? p : NULL;
  v.len = p != NULL ? len : 0;
  return v;
}

static inline dd_slice_f64 dd_slice_f64_make(double *p, size_t len) {
  dd_slice_f64 s;
  s.p = len != 0 ? p : NULL;
  s.len = p != NULL ? len : 0;
  return s;
}

static inline dd_view_f64 dd_slice_f64_view(dd_slice_f64 s) {
  return dd_view_f64_make(s.p, s.len);
}

static inline bool dd_view_u8_eq(dd_view_u8 a, dd_view_u8 b) {
  return a.len == b.len && (a.len == 0 || memcmp(a.p, b.p, a.len) == 0);
}

/* ---- Text
 * ---------------------------------------------------------------------------------------------------
 */

/* UTF-8 bytes with a length, not NUL-terminated. Where a system needs a
   terminator, the code that calls it makes one; every string in a packed block
   is followed by a zero byte. */
typedef struct dd_string {
  const uint8_t *p;
  size_t len;
} dd_string;

/* A list of strings: a command line, dropped paths, a tokenizer's vocabulary.
 */
typedef struct dd_view_string {
  const dd_string *p;
  size_t len;
} dd_view_string;

typedef struct dd_slice_string {
  dd_string *p;
  size_t len;
} dd_slice_string;

/* A string of a literal, as an initialiser, so it stands in a static table and
   a descriptor's field: static const dd_string name = DD_STR("name"); in an
   expression, (dd_string)DD_STR("name") in C. */
#define DD_STR(literal) {(const uint8_t *)("" literal), sizeof("" literal) - 1}

static inline dd_string dd_string_make(const uint8_t *p, size_t len) {
  dd_string s;
  s.p = len != 0 ? p : NULL;
  s.len = p != NULL ? len : 0;
  return s;
}

/* The text of a NUL-terminated string, without its terminator; empty for null.
 */
static inline dd_string dd_string_cstr(const char *s) {
  return s != NULL ? dd_string_make((const uint8_t *)s, strlen(s))
                   : dd_string_make(NULL, 0);
}

static inline dd_view_u8 dd_string_bytes(dd_string s) {
  return dd_view_u8_make(s.p, s.len);
}

static inline dd_string dd_string_of_bytes(dd_view_u8 v) {
  return dd_string_make(v.p, v.len);
}

static inline dd_view_string dd_view_string_make(const dd_string *p,
                                                 size_t len) {
  dd_view_string v;
  v.p = len != 0 ? p : NULL;
  v.len = p != NULL ? len : 0;
  return v;
}

static inline dd_slice_string dd_slice_string_make(dd_string *p, size_t len) {
  dd_slice_string s;
  s.p = len != 0 ? p : NULL;
  s.len = p != NULL ? len : 0;
  return s;
}

/* Byte for byte. */
static inline bool dd_string_eq(dd_string a, dd_string b) {
  return a.len == b.len && (a.len == 0 || memcmp(a.p, b.p, a.len) == 0);
}

/* ---- Checked arithmetic
 * -------------------------------------------------------------------------------------
 */

/* Each writes *out only when the answer fits, and says whether it did. */

static inline bool dd_add_size(size_t a, size_t b, size_t *out) {
  if (b > SIZE_MAX - a) {
    return false;
  }
  *out = a + b;
  return true;
}

static inline bool dd_mul_size(size_t a, size_t b, size_t *out) {
  if (a != 0 && b > SIZE_MAX / a) {
    return false;
  }
  *out = a * b;
  return true;
}

static inline bool dd_size_to_u32(size_t value, uint32_t *out) {
  if (value > UINT32_MAX) {
    return false;
  }
  *out = (uint32_t)value;
  return true;
}

/* value rounded up to a multiple of align, a power of two. */
static inline bool dd_align_size(size_t value, size_t align, size_t *out) {
  size_t sum;
  if (align == 0 || (align & (align - 1)) != 0 ||
      !dd_add_size(value, align - 1, &sum)) {
    return false;
  }
  *out = sum & ~(align - 1);
  return true;
}

/* ---- Outcomes
 * -----------------------------------------------------------------------------------------------
 */

/* The one status every library returns; DD_OK is zero. A library says more in a
   dd_error's text, never with a status of its own; an outcome two libraries
   need is added here. */
typedef enum dd_status {
  DD_OK = 0,
  /* The call was given what it cannot take: a null it needs, an empty path, a
     view with no pixels, a bad option. */
  DD_INVALID_ARGUMENT,
  /* A format, an option or an operation this build or this system does not
     provide. */
  DD_UNSUPPORTED,
  /* What the data holds breaks its format's rules. */
  DD_MALFORMED,
  /* The data ends before what it describes. */
  DD_TRUNCATED,
  /* More than a format, a field or a ref can hold. */
  DD_TOO_LARGE,
  /* The caller's buffer cannot hold the answer. Nothing is written to it; where
     the call says, the size it needs is. */
  DD_TOO_SMALL,
  /* The allocator refused. */
  DD_NO_MEMORY,
  /* A fixed limit or the caller's budget was reached. */
  DD_LIMIT,
  /* No file, folder, entry, record, variable, process or device of that name.
   */
  DD_NOT_FOUND,
  /* A name that must be free is taken. */
  DD_EXISTS,
  /* The system refused: permissions, a read-only file, another holder. */
  DD_ACCESS_DENIED,
  /* A file operation was given a directory. */
  DD_IS_DIRECTORY,
  /* A directory operation was given a file. */
  DD_NOT_DIRECTORY,
  /* A directory to remove still has entries. */
  DD_NOT_EMPTY,
  /* The file is not the one the work was planned from, or changed while it was
     read. */
  DD_CHANGED,
  /* A read, a write or another system call failed; the error's text carries the
     system's words. */
  DD_IO,
  /* The caller's sink, host or peer refused. */
  DD_REFUSED,
  /* The caller asked to stop. */
  DD_CANCELLED,
  /* A wait ran out. */
  DD_TIMEOUT
} dd_status;

enum { DD_STATUS_COUNT = 20 };

/* The status's name in lower-case words, as a static string: "too small";
 * "unknown status" for a value that is none. */
static inline dd_string dd_status_name(dd_status status) {
  switch (status) {
  case DD_OK:
    return dd_string_cstr("ok");
  case DD_INVALID_ARGUMENT:
    return dd_string_cstr("invalid argument");
  case DD_UNSUPPORTED:
    return dd_string_cstr("unsupported");
  case DD_MALFORMED:
    return dd_string_cstr("malformed");
  case DD_TRUNCATED:
    return dd_string_cstr("truncated");
  case DD_TOO_LARGE:
    return dd_string_cstr("too large");
  case DD_TOO_SMALL:
    return dd_string_cstr("too small");
  case DD_NO_MEMORY:
    return dd_string_cstr("no memory");
  case DD_LIMIT:
    return dd_string_cstr("limit reached");
  case DD_NOT_FOUND:
    return dd_string_cstr("not found");
  case DD_EXISTS:
    return dd_string_cstr("already exists");
  case DD_ACCESS_DENIED:
    return dd_string_cstr("access denied");
  case DD_IS_DIRECTORY:
    return dd_string_cstr("is a directory");
  case DD_NOT_DIRECTORY:
    return dd_string_cstr("not a directory");
  case DD_NOT_EMPTY:
    return dd_string_cstr("not empty");
  case DD_CHANGED:
    return dd_string_cstr("changed");
  case DD_IO:
    return dd_string_cstr("i/o error");
  case DD_REFUSED:
    return dd_string_cstr("refused");
  case DD_CANCELLED:
    return dd_string_cstr("cancelled");
  case DD_TIMEOUT:
    return dd_string_cstr("timed out");
  }
  return dd_string_cstr("unknown status");
}

/* A status checked as it comes from a number: a record's field, another
 * process. Out of range is DD_MALFORMED. */
static inline dd_status dd_status_from_u32(uint32_t value) {
  return value < (uint32_t)DD_STATUS_COUNT ? (dd_status)value : DD_MALFORMED;
}

/* A failure that must say why. A call that takes one writes it only when it
   fails, and it may be null where the caller does not need the words. text is
   UTF-8, NUL-terminated, empty when there is nothing more to say. */
typedef struct dd_error {
  dd_status status;
  char text[256];
} dd_error;

/* Fills e, when it is not null, with status and text - cut to fit at a
 * character's boundary - and returns status. */
static inline dd_status dd_fail(dd_error *e, dd_status status, dd_string text) {
  size_t n;
  if (e == NULL) {
    return status;
  }
  e->status = status;
  n = text.len < sizeof e->text - 1 ? text.len : sizeof e->text - 1;
  while (n > 0 && n < text.len && (text.p[n] & 0xC0u) == 0x80u) {
    --n;
  }
  if (n != 0) {
    memcpy(e->text, text.p, n);
  }
  e->text[n] = '\0';
  return status;
}

/* ---- Memory
 * -------------------------------------------------------------------------------------------------
 */

/* The allocator the application provides: over malloc and free in one file of
   its own, or sys's heap on libdesktop. It is the program's only door to the
   heap: a library has none of its own, and takes this from its caller wherever
   it returns memory that outlives the call. Frees are sized - an instance
   records its size, a block's header holds it, a chunk carries it - so an
   allocator keeps no header of its own and a tally checks every free. */
typedef struct dd_allocator {
  /* size bytes, aligned to at least 8 and not zeroed; null when refused. A size
   * of 0 may answer null. */
  void *(*alloc)(void *ctx, size_t size);
  /* Gives back what alloc returned, with the size it was asked for. Null is
   * ignored. */
  void (*free)(void *ctx, void *p, size_t size);
  void *ctx;
} dd_allocator;

static inline void *dd_alloc(const dd_allocator *a, size_t size) {
  return a->alloc(a->ctx, size);
}

static inline void dd_free(const dd_allocator *a, void *p, size_t size) {
  if (p != NULL) {
    a->free(a->ctx, p, size);
  }
}

/* ---- Arenas
 * -------------------------------------------------------------------------------------------------
 */

/* Scratch: a fixed arena over a block the caller supplies, or a growable one
   taking chunks from the caller's allocator. Chunks never move. Nothing in an
   arena is freed alone: it is freed whole, or restored to a mark. Once it
   refuses a piece it refuses every one until restored, so a run of pieces is
   checked once, at its end. */
typedef struct dd_arena_chunk {
  struct dd_arena_chunk *prev; /* the chunk taken before it, or null */
  size_t size; /* the whole chunk, header included: what its free is told */
} dd_arena_chunk;

typedef struct dd_arena {
  uint8_t *base;          /* the region pieces come from now */
  size_t cap;             /* its size */
  size_t used;            /* bytes handed out from it */
  dd_arena_chunk *chunks; /* chunks this arena took, newest first */
  const dd_allocator
      *alloc; /* where a growable arena's chunks come from; null: fixed */
  size_t chunk_size; /* the least a new chunk holds */
  bool failed;       /* a piece was refused; stays set until a restore */
} dd_arena;

typedef struct dd_arena_mark {
  dd_arena_chunk *chunks;
  uint8_t *base;
  size_t cap;
  size_t used;
} dd_arena_mark;

/* A fixed arena over block, which it hands out in pieces and does not own. */
static inline void dd_arena_init(dd_arena *a, dd_slice_u8 block) {
  a->base = block.p;
  a->cap = block.len;
  a->used = 0;
  a->chunks = NULL;
  a->alloc = NULL;
  a->chunk_size = 0;
  a->failed = false;
}

/* A growable arena: chunks of at least chunk_size bytes (0: 64 KiB) from alloc,
 * which must outlive the arena. */
static inline void dd_arena_init_growable(dd_arena *a,
                                          const dd_allocator *alloc,
                                          size_t chunk_size) {
  a->base = NULL;
  a->cap = 0;
  a->used = 0;
  a->chunks = NULL;
  a->alloc = alloc;
  a->chunk_size = chunk_size != 0 ? chunk_size : (size_t)65536;
  a->failed = false;
}

/* A growable arena that hands out first - the caller's block, which it does not
   own - before it takes any chunk from alloc. A mark taken before anything was
   handed out restores to first; a free forgets it. */
static inline void dd_arena_init_growable_over(dd_arena *a, dd_slice_u8 first,
                                               const dd_allocator *alloc,
                                               size_t chunk_size) {
  dd_arena_init_growable(a, alloc, chunk_size);
  a->base = first.p;
  a->cap = first.len;
}

/* Under AddressSanitizer, the bytes of a chunk nothing has been handed out
   from, or given back by a restore, are poisoned, so a piece read past its end
   or used after its restore is reported where it happens. Pieces lie end to
   end, without red zones between them, and a caller's block is never poisoned:
   the caller owns it. Without it, nothing. */
static inline void dd_arena_poison(const void *p, size_t n) {
#if defined(ASAN_POISON_MEMORY_REGION)
  ASAN_POISON_MEMORY_REGION(p, n);
#else
  (void)p;
  (void)n;
#endif
}

static inline void dd_arena_unpoison(const void *p, size_t n) {
#if defined(ASAN_UNPOISON_MEMORY_REGION)
  ASAN_UNPOISON_MEMORY_REGION(p, n);
#else
  (void)p;
  (void)n;
#endif
}

/* Whether pieces come from the newest chunk the arena took, rather than from a
 * caller's block. */
static inline bool dd_arena_in_chunk(const dd_arena *a) {
  return a->chunks != NULL && a->base == (uint8_t *)(a->chunks + 1);
}

/* Gives a chunk back to the allocator, usable again by whoever it hands the
 * memory to next. */
static inline void dd_arena_give_back(const dd_arena *a, dd_arena_chunk *c) {
  dd_arena_unpoison(c + 1, c->size - sizeof(dd_arena_chunk));
  a->alloc->free(a->alloc->ctx, c, c->size);
}

/* Gives back every chunk the arena took; a fixed arena starts over. Nothing
 * that came from it may be used after. */
static inline void dd_arena_free(dd_arena *a) {
  while (a->chunks != NULL) {
    dd_arena_chunk *c = a->chunks;
    a->chunks = c->prev;
    dd_arena_give_back(a, c);
  }
  if (a->alloc != NULL) {
    a->base = NULL;
    a->cap = 0;
  }
  a->used = 0;
  a->failed = false;
}

static inline dd_arena_mark dd_arena_save(const dd_arena *a) {
  dd_arena_mark m;
  m.chunks = a->chunks;
  m.base = a->base;
  m.cap = a->cap;
  m.used = a->used;
  return m;
}

/* Gives back everything handed out since the mark, the chunks taken since
   included, and clears failed. Marks are restored newest first. */
static inline void dd_arena_restore(dd_arena *a, dd_arena_mark m) {
  while (a->chunks != NULL && a->chunks != m.chunks) {
    dd_arena_chunk *c = a->chunks;
    a->chunks = c->prev;
    dd_arena_give_back(a, c);
  }
  a->base = m.base;
  a->cap = m.cap;
  a->used = m.used;
  a->failed = false;
  if (dd_arena_in_chunk(a)) {
    dd_arena_poison(a->base + a->used, a->cap - a->used);
  }
}

/* size bytes at align (a power of two), as they come: for a buffer whose next
   step writes every byte. Null, with failed set, when refused. */
static inline void *dd_arena_alloc_uninit(dd_arena *a, size_t size,
                                          size_t align) {
  size_t pad;
  size_t start;
  size_t end;
  size_t want;
  size_t total;
  dd_arena_chunk *c;
  if (a->failed || align == 0 || (align & (align - 1)) != 0) {
    a->failed = true;
    return NULL;
  }
  if (a->base != NULL) {
    pad = (size_t)((align - ((uintptr_t)(a->base + a->used) & (align - 1))) &
                   (align - 1));
    if (dd_add_size(a->used, pad, &start) && dd_add_size(start, size, &end) &&
        end <= a->cap) {
      a->used = end;
      if (dd_arena_in_chunk(a)) {
        dd_arena_unpoison(a->base + start, size);
      }
      return a->base + start;
    }
  }
  if (a->alloc == NULL || !dd_add_size(size, align, &want) ||
      !dd_add_size(want, sizeof(dd_arena_chunk), &total)) {
    a->failed = true;
    return NULL;
  }
  if (total < a->chunk_size) {
    total = a->chunk_size;
  }
  c = (dd_arena_chunk *)a->alloc->alloc(a->alloc->ctx, total);
  if (c == NULL) {
    a->failed = true;
    return NULL;
  }
  c->prev = a->chunks;
  c->size = total;
  a->chunks = c;
  a->base = (uint8_t *)(c + 1);
  a->cap = total - sizeof(dd_arena_chunk);
  pad = (size_t)((align - ((uintptr_t)a->base & (align - 1))) & (align - 1));
  a->used = pad + size;
  dd_arena_poison(a->base, a->cap);
  dd_arena_unpoison(a->base + pad, size);
  return a->base + pad;
}

/* Makes sure the region pieces come from has size bytes free, taking a chunk
   now if it must, so that a mark taken after it keeps that chunk across
   restores: a call that marks and restores on every use then takes its memory
   once. False, with failed set, when refused. */
static inline bool dd_arena_reserve(dd_arena *a, size_t size) {
  if (!a->failed && a->base != NULL && a->cap - a->used >= size) {
    return true;
  }
  if (dd_arena_alloc_uninit(a, size, 1) == NULL) {
    return false;
  }
  a->used -= size;
  if (dd_arena_in_chunk(a)) {
    dd_arena_poison(a->base + a->used, size);
  }
  return true;
}

/* size zeroed bytes at align; null, with failed set, when refused. */
static inline void *dd_arena_alloc(dd_arena *a, size_t size, size_t align) {
  void *p = dd_arena_alloc_uninit(a, size, align);
  if (p != NULL && size != 0) {
    memset(p, 0, size);
  }
  return p;
}

/* count records of size bytes, zeroed, the product checked. */
static inline void *dd_arena_array(dd_arena *a, size_t count, size_t size,
                                   size_t align) {
  size_t bytes;
  if (!dd_mul_size(count, size, &bytes)) {
    a->failed = true;
    return NULL;
  }
  return dd_arena_alloc(a, bytes, align);
}

/* len zeroed bytes; empty when refused. */
static inline dd_slice_u8 dd_arena_bytes(dd_arena *a, size_t len) {
  return dd_slice_u8_make((uint8_t *)dd_arena_alloc(a, len, 1), len);
}

/* A copy of s with a zero byte after it, which the string does not count; null
 * when refused - an empty copy is not. */
static inline dd_string dd_arena_string(dd_arena *a, dd_string s) {
  size_t n;
  uint8_t *p;
  if (!dd_add_size(s.len, 1, &n)) {
    a->failed = true;
    return dd_string_make(NULL, 0);
  }
  p = (uint8_t *)dd_arena_alloc_uninit(a, n, 1);
  if (p == NULL) {
    return dd_string_make(NULL, 0);
  }
  if (s.len != 0) {
    memcpy(p, s.p, s.len);
  }
  p[s.len] = 0;
  {
    /* not dd_string_make: an empty copy keeps its pointer, so only a refusal
     * answers null */
    dd_string r;
    r.p = p;
    r.len = s.len;
    return r;
  }
}

/* old (old_size bytes, or null) grown to new_size: in place when it is the
   newest piece and the chunk has room, else a copy; the bytes added are zeroed.
   Null, with failed set and old untouched, when refused. */
static inline void *dd_arena_grow(dd_arena *a, void *old, size_t old_size,
                                  size_t new_size, size_t align) {
  uint8_t *p;
  if (old != NULL && new_size >= old_size && a->base != NULL && !a->failed &&
      (uint8_t *)old + old_size == a->base + a->used) {
    size_t start = (size_t)((uint8_t *)old - a->base);
    size_t end;
    if (dd_add_size(start, new_size, &end) && end <= a->cap) {
      if (dd_arena_in_chunk(a)) {
        dd_arena_unpoison(old, new_size);
      }
      memset((uint8_t *)old + old_size, 0, new_size - old_size);
      a->used = end;
      return old;
    }
  }
  p = (uint8_t *)dd_arena_alloc_uninit(a, new_size, align);
  if (p == NULL) {
    return NULL;
  }
  if (old != NULL && old_size != 0) {
    memcpy(p, old, old_size < new_size ? old_size : new_size);
  }
  if (new_size > old_size) {
    memset(p + old_size, 0, new_size - old_size);
  }
  return p;
}

/* ---- Packed blocks
 * ------------------------------------------------------------------------------------------
 */

/* Bytes inside the block that owns it: how a packed result refers to its own
 * text and blobs. */
typedef struct dd_ref {
  uint32_t off;
  uint32_t len;
} dd_ref;

/* Records inside the block that owns them: count records of the type the field
 * names. */
typedef struct dd_span {
  uint32_t off;
  uint32_t count;
} dd_span;

/* The start of every packed result: the first member of the result's struct, at
   the start of its memory, which is aligned to 8. The block holds no pointer,
   so it can be copied, kept, handed to another thread, written to a cache and
   read back (dd_block_check) by any build with the same layout version. */
typedef struct dd_block {
  uint32_t magic;   /* the library and the kind of result */
  uint32_t version; /* the layout's version */
  uint32_t size;    /* the whole block in bytes, this header included */
  uint32_t tag;     /* the caller's, from dd_pack: a generation, or 0 */
} dd_block;

/* The bytes r covers in b; empty unless r lies inside b. Valid as long as b is.
 */
static inline dd_view_u8 dd_block_bytes(const dd_block *b, dd_ref r) {
  if (b == NULL || r.len == 0 || (uint64_t)r.off + r.len > b->size) {
    return dd_view_u8_make(NULL, 0);
  }
  return dd_view_u8_make((const uint8_t *)b + r.off, r.len);
}

/* The text r covers in b; empty unless r lies inside b with a zero byte after
 * it. Valid as long as b is. */
static inline dd_string dd_block_string(const dd_block *b, dd_ref r) {
  const uint8_t *p;
  if (b == NULL || (uint64_t)r.off + r.len >= b->size) {
    return dd_string_make(NULL, 0);
  }
  p = (const uint8_t *)b + r.off;
  if (p[r.len] == 0) {
    dd_string text;
    text.p = p;
    text.len = r.len;
    return text;
  }
  return dd_string_make(NULL, 0);
}

/* The records s covers in b, and their number in *count; null, with *count 0,
   unless they lie inside b, aligned to record_align. A library's typed
   accessors are written over this. */
static inline const void *dd_block_array(const dd_block *b, dd_span s,
                                         size_t record_size,
                                         size_t record_align, size_t *count) {
  *count = 0;
  if (b == NULL || s.count == 0 || record_size == 0 ||
      record_size > UINT32_MAX || record_align == 0 ||
      (record_align & (record_align - 1)) != 0 ||
      (s.off & (record_align - 1)) != 0 ||
      (uint64_t)s.off + (uint64_t)s.count * (uint64_t)record_size > b->size) {
    return NULL;
  }
  *count = s.count;
  return (const uint8_t *)b + s.off;
}

/* bytes as a block of this magic and version - one read back from a cache - or
   null unless it is exactly one: aligned to 8, and its header's size its
   length. The block lives in bytes. */
static inline const dd_block *dd_block_check(dd_view_u8 bytes, uint32_t magic,
                                             uint32_t version) {
  dd_block h;
  if (bytes.len < sizeof h || ((uintptr_t)bytes.p & 7u) != 0) {
    return NULL;
  }
  memcpy(&h, bytes.p, sizeof h);
  if (h.magic != magic || h.version != version || h.size != bytes.len) {
    return NULL;
  }
  return (const dd_block *)bytes.p;
}

/* Gives back a block a library allocated through alloc: what dd_pack's
   allocated said. Null is ignored; a block in the caller's buffer is never
   freed. The one place const is cast away. */
static inline void dd_block_free(const dd_block *b, const dd_allocator *alloc) {
  if (b != NULL) {
    alloc->free(alloc->ctx, (void *)(uintptr_t)b, b->size);
  }
}

/* Where a packed result goes: the caller's buffer first, then the caller's
 * allocator. */
typedef struct dd_pack {
  dd_slice_u8 buffer; /* read: tried first, when it is aligned to 8 and large
                         enough; may be empty */
  const dd_allocator *alloc; /* read: used when the buffer is too small; null:
                                answer DD_TOO_SMALL instead */
  uint32_t tag;              /* read: written into the block's header */
  size_t needed;  /* written: the result's size, whether it fit, was allocated,
                     or neither */
  bool allocated; /* written: the result came from alloc, and goes back with
                     dd_block_free */
} dd_pack;

/* A pack into buffer alone, which answers DD_TOO_SMALL and the size needed when
 * it does not fit. */
static inline dd_pack dd_pack_into(dd_slice_u8 buffer) {
  dd_pack p;
  p.buffer = buffer;
  p.alloc = NULL;
  p.tag = 0;
  p.needed = 0;
  p.allocated = false;
  return p;
}

/* A pack from alloc alone. */
static inline dd_pack dd_pack_alloc(const dd_allocator *alloc) {
  dd_pack p = dd_pack_into(dd_slice_u8_make(NULL, 0));
  p.alloc = alloc;
  return p;
}

/* Lays out a packed result. A layout function runs twice over the same draft -
   measuring, with base null, then writing into zeroed memory of exactly the
   size measured - and its first call reserves the result's own struct, which
   begins with the dd_block that dd_pack_make fills in. */
typedef struct dd_packer {
  uint8_t *base; /* the block being written; null while measuring */
  size_t cap;    /* its size, while writing */
  size_t used;   /* bytes laid out so far */
  bool failed;   /* the layout passed what a ref reaches, 4 GB, or what was
                    measured */
  dd_ref first;  /* the first space the layout reserved */
  bool began;    /* the layout reserved something, even when first.len was 0 */
} dd_packer;

typedef void dd_layout_fn(dd_packer *p, const void *draft);

/* size bytes at align (a power of two, at most 8): where they are. */
static inline dd_ref dd_pack_space(dd_packer *p, size_t size, size_t align) {
  dd_ref r = {0, 0};
  size_t start;
  size_t end;
  if (p->failed || align > 8 || !dd_align_size(p->used, align, &start) ||
      !dd_add_size(start, size, &end) || end > UINT32_MAX ||
      (p->base != NULL && end > p->cap)) {
    p->failed = true;
    return r;
  }
  p->used = end;
  r.off = (uint32_t)start;
  r.len = (uint32_t)size;
  if (!p->began) {
    p->first = r;
    p->began = true;
  }
  return r;
}

/* The bytes r covers, to fill in while writing; null while measuring or once
 * the layout has failed. */
static inline void *dd_packer_at(const dd_packer *p, dd_ref r) {
  return p->base != NULL && !p->failed && r.len != 0 ? p->base + r.off : NULL;
}

/* The records s covers, to fill in while writing; null while measuring or once
 * the layout has failed. */
static inline void *dd_packer_records(const dd_packer *p, dd_span s) {
  return p->base != NULL && !p->failed && s.count != 0 ? p->base + s.off : NULL;
}

/* A copy of bytes: where it is. */
static inline dd_ref dd_pack_bytes(dd_packer *p, dd_view_u8 bytes) {
  dd_ref r = dd_pack_space(p, bytes.len, 1);
  uint8_t *at = (uint8_t *)dd_packer_at(p, r);
  if (at != NULL) {
    memcpy(at, bytes.p, bytes.len);
  }
  return r;
}

/* A copy of s with a zero byte after it, which the ref does not count: where it
 * is. */
static inline dd_ref dd_pack_string(dd_packer *p, dd_string s) {
  size_t n;
  dd_ref r = {0, 0};
  if (!dd_add_size(s.len, 1, &n)) {
    p->failed = true;
    return r;
  }
  r = dd_pack_space(p, n, 1);
  if (p->base != NULL && !p->failed && s.len != 0) {
    memcpy(p->base + r.off, s.p, s.len);
  }
  r.len = r.len != 0 ? r.len - 1 : 0;
  return r;
}

/* count records of record_size bytes at record_align: where they are, to fill
 * in through dd_packer_records. */
static inline dd_span dd_pack_array(dd_packer *p, size_t count,
                                    size_t record_size, size_t record_align) {
  dd_span s = {0, 0};
  size_t bytes;
  dd_ref r;
  if (count > UINT32_MAX || !dd_mul_size(count, record_size, &bytes)) {
    p->failed = true;
    return s;
  }
  r = dd_pack_space(p, bytes, record_align);
  if (!p->failed) {
    s.off = r.off;
    s.count = (uint32_t)count;
  }
  return s;
}

/* Measures with layout, places the block - in the pack's buffer when it fits,
   else one allocation of exactly its size
   - writes it with layout again, checks the two passes agreed and fills in the
   header. DD_TOO_LARGE past 4 GB, DD_TOO_SMALL (with needed set) with no
   allocator and too small a buffer, DD_NO_MEMORY when the allocator refuses,
   and DD_INVALID_ARGUMENT when the layout wrote other than it measured - a bug
   in it, which the library's base checks. On failure *out is untouched and
   nothing is held. */
static inline dd_status dd_pack_make(dd_layout_fn *layout, const void *draft,
                                     uint32_t magic, uint32_t version,
                                     dd_pack *pack, const dd_block **out) {
  dd_packer m;
  dd_packer w;
  uint8_t *mem = NULL;
  dd_block h;
  memset(&m, 0, sizeof m);
  layout(&m, draft);
  pack->allocated = false;
  if (m.failed || m.first.off != 0 || m.first.len < sizeof(dd_block)) {
    return m.failed ? DD_TOO_LARGE : DD_INVALID_ARGUMENT;
  }
  if (m.used < sizeof(dd_block)) {
    return DD_INVALID_ARGUMENT;
  }
  pack->needed = m.used;
  if (pack->buffer.p != NULL && pack->buffer.len >= m.used &&
      ((uintptr_t)pack->buffer.p & 7u) == 0) {
    mem = pack->buffer.p;
  } else if (pack->alloc != NULL) {
    mem = (uint8_t *)pack->alloc->alloc(pack->alloc->ctx, m.used);
    if (mem == NULL) {
      return DD_NO_MEMORY;
    }
    pack->allocated = true;
  } else {
    return DD_TOO_SMALL;
  }
  memset(mem, 0, m.used);
  memset(&w, 0, sizeof w);
  w.base = mem;
  w.cap = m.used;
  layout(&w, draft);
  if (w.failed || w.used != m.used || w.first.off != m.first.off ||
      w.first.len != m.first.len) {
    if (pack->allocated) {
      pack->alloc->free(pack->alloc->ctx, mem, m.used);
      pack->allocated = false;
    }
    return DD_INVALID_ARGUMENT;
  }
  h.magic = magic;
  h.version = version;
  h.size = (uint32_t)m.used;
  h.tag = pack->tag;
  memcpy(mem, &h, sizeof h);
  *out = (const dd_block *)mem;
  return DD_OK;
}

/* ---- The bounded reader and writer
 * -------------------------------------------------------------------------- */

/* Untrusted bytes are read through a reader: a read past the end yields zeros
   and sets failed, which stays set, so a parser checks once, after a structure.
 */
typedef struct dd_reader {
  dd_view_u8 in;
  size_t pos;
  bool failed;
} dd_reader;

static inline dd_reader dd_reader_make(dd_view_u8 in) {
  dd_reader r;
  r.in = in;
  r.pos = 0;
  r.failed = false;
  return r;
}

static inline size_t dd_reader_left(const dd_reader *r) {
  return r->failed ? 0 : r->in.len - r->pos;
}

/* The next n bytes, or an empty view, with failed set, when fewer are left. */
static inline dd_view_u8 dd_read_bytes(dd_reader *r, size_t n) {
  dd_view_u8 v;
  if (r->failed || n > r->in.len - r->pos) {
    r->failed = true;
    return dd_view_u8_make(NULL, 0);
  }
  v = n != 0 ? dd_view_u8_make(r->in.p + r->pos, n) : dd_view_u8_make(NULL, 0);
  r->pos += n;
  return v;
}

static inline void dd_read_skip(dd_reader *r, size_t n) {
  (void)dd_read_bytes(r, n);
}

/* Moves to an absolute position; past the end fails. */
static inline void dd_read_seek(dd_reader *r, size_t pos) {
  if (r->failed || pos > r->in.len) {
    r->failed = true;
  } else {
    r->pos = pos;
  }
}

static inline uint8_t dd_read_u8(dd_reader *r) {
  dd_view_u8 b = dd_read_bytes(r, 1);
  return b.len == 1 ? b.p[0] : 0;
}

static inline uint16_t dd_read_u16le(dd_reader *r) {
  dd_view_u8 b = dd_read_bytes(r, 2);
  return b.len == 2 ? (uint16_t)((uint32_t)b.p[0] | ((uint32_t)b.p[1] << 8))
                    : 0;
}

static inline uint16_t dd_read_u16be(dd_reader *r) {
  dd_view_u8 b = dd_read_bytes(r, 2);
  return b.len == 2 ? (uint16_t)(((uint32_t)b.p[0] << 8) | (uint32_t)b.p[1])
                    : 0;
}

static inline uint32_t dd_read_u32le(dd_reader *r) {
  dd_view_u8 b = dd_read_bytes(r, 4);
  if (b.len != 4) {
    return 0;
  }
  return (uint32_t)b.p[0] | ((uint32_t)b.p[1] << 8) | ((uint32_t)b.p[2] << 16) |
         ((uint32_t)b.p[3] << 24);
}

static inline uint32_t dd_read_u32be(dd_reader *r) {
  dd_view_u8 b = dd_read_bytes(r, 4);
  if (b.len != 4) {
    return 0;
  }
  return ((uint32_t)b.p[0] << 24) | ((uint32_t)b.p[1] << 16) |
         ((uint32_t)b.p[2] << 8) | (uint32_t)b.p[3];
}

static inline uint64_t dd_read_u64le(dd_reader *r) {
  uint64_t lo = dd_read_u32le(r);
  uint64_t hi = dd_read_u32le(r);
  return lo | (hi << 32);
}

static inline uint64_t dd_read_u64be(dd_reader *r) {
  uint64_t hi = dd_read_u32be(r);
  uint64_t lo = dd_read_u32be(r);
  return (hi << 32) | lo;
}

/* Writes past the end are dropped and set failed, which stays set; wanted still
   counts them, so a writer over too small a buffer - or an empty one - measures
   what the whole needs, for a DD_TOO_SMALL that says how much. */
typedef struct dd_writer {
  dd_slice_u8 out;
  size_t pos;
  bool failed;
  size_t wanted; /* every byte asked of it, those past the end included: what
                    out must hold for all of it */
} dd_writer;

static inline dd_writer dd_writer_make(dd_slice_u8 out) {
  dd_writer w;
  w.out = out;
  w.pos = 0;
  w.failed = false;
  w.wanted = 0;
  return w;
}

/* What has been written so far. */
static inline dd_view_u8 dd_writer_written(const dd_writer *w) {
  return dd_view_u8_make(w->out.p, w->pos);
}

static inline void dd_write_bytes(dd_writer *w, dd_view_u8 src) {
  w->wanted = src.len <= SIZE_MAX - w->wanted ? w->wanted + src.len : SIZE_MAX;
  if (w->failed || src.len > w->out.len - w->pos) {
    w->failed = true;
    return;
  }
  if (src.len != 0) {
    memcpy(w->out.p + w->pos, src.p, src.len);
  }
  w->pos += src.len;
}

static inline void dd_write_u8(dd_writer *w, uint8_t value) {
  dd_write_bytes(w, dd_view_u8_make(&value, 1));
}

static inline void dd_write_u16le(dd_writer *w, uint16_t value) {
  uint8_t b[2];
  b[0] = (uint8_t)value;
  b[1] = (uint8_t)(value >> 8);
  dd_write_bytes(w, dd_view_u8_make(b, 2));
}

static inline void dd_write_u16be(dd_writer *w, uint16_t value) {
  uint8_t b[2];
  b[0] = (uint8_t)(value >> 8);
  b[1] = (uint8_t)value;
  dd_write_bytes(w, dd_view_u8_make(b, 2));
}

static inline void dd_write_u32le(dd_writer *w, uint32_t value) {
  uint8_t b[4];
  b[0] = (uint8_t)value;
  b[1] = (uint8_t)(value >> 8);
  b[2] = (uint8_t)(value >> 16);
  b[3] = (uint8_t)(value >> 24);
  dd_write_bytes(w, dd_view_u8_make(b, 4));
}

static inline void dd_write_u32be(dd_writer *w, uint32_t value) {
  uint8_t b[4];
  b[0] = (uint8_t)(value >> 24);
  b[1] = (uint8_t)(value >> 16);
  b[2] = (uint8_t)(value >> 8);
  b[3] = (uint8_t)value;
  dd_write_bytes(w, dd_view_u8_make(b, 4));
}

static inline void dd_write_u64le(dd_writer *w, uint64_t value) {
  dd_write_u32le(w, (uint32_t)value);
  dd_write_u32le(w, (uint32_t)(value >> 32));
}

static inline void dd_write_u64be(dd_writer *w, uint64_t value) {
  dd_write_u32be(w, (uint32_t)(value >> 32));
  dd_write_u32be(w, (uint32_t)value);
}

/* ---- Pictures
 * -----------------------------------------------------------------------------------------------
 */

/* How a picture's pixels lie in memory, shared by libfiles, libmug and
 * libdesktop. */
typedef enum dd_pixel_format {
  /* Four bytes a pixel: blue, green, red, and one that carries no colour -
     Direct3D's B8G8R8X8, a 32-bit DIB. */
  DD_PIXEL_BGRX8 = 0,
  /* Planar 4:2:0 YCbCr: rows of 8-bit luma, then half as many rows of
     interleaved Cb, Cr pairs - Direct3D's NV12. */
  DD_PIXEL_NV12 = 1,
  /* Four bytes a pixel: blue, green, red and straight alpha. */
  DD_PIXEL_BGRA8 = 2,
  /* Eight bytes a pixel: red, green, blue and a fourth channel, 16 bits each in
     the machine's byte order; the fourth is 65535 in RGBX16 and straight alpha
     in RGBA16. */
  DD_PIXEL_RGBX16 = 3,
  DD_PIXEL_RGBA16 = 4,
  /* One byte a pixel of luma. */
  DD_PIXEL_GRAY8 = 5,
  /* NV12's layout with 16-bit samples, 10 bits used in the high bits -
     Direct3D's P010, for HDR video. */
  DD_PIXEL_P010 = 6
} dd_pixel_format;

enum { DD_PIXEL_FORMAT_COUNT = 7 };

/* How the stored pixels are turned to be shown, numbered as EXIF numbers it.
   DD_ORIENTATION_NONE - none stated - is shown as stored, as TOP_LEFT is, and
   is what a zeroed view holds. */
typedef enum dd_orientation {
  DD_ORIENTATION_NONE = 0,
  DD_ORIENTATION_TOP_LEFT = 1,
  DD_ORIENTATION_TOP_RIGHT = 2,
  DD_ORIENTATION_BOTTOM_RIGHT = 3,
  DD_ORIENTATION_BOTTOM_LEFT = 4,
  DD_ORIENTATION_LEFT_TOP = 5,
  DD_ORIENTATION_RIGHT_TOP = 6,
  DD_ORIENTATION_RIGHT_BOTTOM = 7,
  DD_ORIENTATION_LEFT_BOTTOM = 8
} dd_orientation;

/* An orientation from a file's number: 1 to 8, and NONE for anything else. */
static inline dd_orientation dd_orientation_from_u32(uint32_t value) {
  return value >= 1 && value <= 8 ? (dd_orientation)value : DD_ORIENTATION_NONE;
}

/* Whether o turns a picture a quarter turn either way, which swaps its width
 * and height. */
static inline bool dd_orientation_swaps_axes(dd_orientation o) {
  return o >= DD_ORIENTATION_LEFT_TOP && o <= DD_ORIENTATION_LEFT_BOTTOM;
}

/* The matrix planar pixels convert with. DEFAULT is BT.601, as JPEG and most
 * stills are. */
typedef enum dd_yuv_matrix {
  DD_YUV_DEFAULT = 0,
  DD_YUV_BT601 = 1,
  DD_YUV_BT709 = 2,
  DD_YUV_BT2020 = 3
} dd_yuv_matrix;

/* Where 4:2:0 chroma lies against its luma. */
typedef enum dd_chroma_siting {
  DD_CHROMA_CENTRE = 0,
  DD_CHROMA_LEFT = 1,
  DD_CHROMA_TOP_LEFT = 2,
  DD_CHROMA_TOP = 3,
  DD_CHROMA_BOTTOM_LEFT = 4,
  DD_CHROMA_BOTTOM = 5
} dd_chroma_siting;

/* Bytes one pixel takes; for NV12 and P010, one luma sample's. */
static inline size_t dd_pixel_bytes(dd_pixel_format format) {
  size_t bytes = 4;
  switch (format) {
  case DD_PIXEL_BGRX8:
  case DD_PIXEL_BGRA8:
    bytes = 4;
    break;
  case DD_PIXEL_RGBX16:
  case DD_PIXEL_RGBA16:
    bytes = 8;
    break;
  case DD_PIXEL_NV12:
  case DD_PIXEL_GRAY8:
    bytes = 1;
    break;
  case DD_PIXEL_P010:
    bytes = 2;
    break;
  }
  return bytes;
}

static inline bool dd_pixel_is_planar(dd_pixel_format format) {
  return format == DD_PIXEL_NV12 || format == DD_PIXEL_P010;
}

/* The least stride and the whole size, in bytes, of a picture width by height
   in format with its planes one after another: for NV12 and P010, (height + 1)
   / 2 rows of chroma follow the luma at the same stride, a row rounded up to an
   even number of samples. False, with nothing written, for an empty size or one
   that does not fit. */
static inline bool dd_image_layout(dd_pixel_format format, int32_t width,
                                   int32_t height, size_t *stride,
                                   size_t *size) {
  size_t w;
  size_t h;
  size_t row;
  size_t rows;
  size_t total;
  if ((int32_t)format < (int32_t)DD_PIXEL_BGRX8 ||
      (int32_t)format > (int32_t)DD_PIXEL_P010 || width <= 0 || height <= 0) {
    return false;
  }
  w = (size_t)width;
  h = (size_t)height;
  rows = h;
  if (dd_pixel_is_planar(format)) {
    w += w & 1u;
    rows = h + (h + 1) / 2;
  }
  if (!dd_mul_size(w, dd_pixel_bytes(format), &row) ||
      row > (size_t)PTRDIFF_MAX || !dd_mul_size(row, rows, &total)) {
    return false;
  }
  *stride = row;
  *size = total;
  return true;
}

/* Pixels a caller holds, read and never written: height rows of width pixels,
   stride bytes apart, as stored - not turned by their orientation. A view
   borrows: a library reads its pixels during a call and keeps nothing after it
   returns, unless its header says otherwise. A zeroed view is empty. */
typedef struct dd_image_view {
  const uint8_t *pixels;
  ptrdiff_t
      stride; /* bytes from one row to the next: at least a row's pixels */
  int32_t width;
  int32_t height;
  dd_pixel_format format;
  bool limited_range; /* NV12, P010 and GRAY8: samples coded at video's range,
                         16 to 235, not 0 to 255 */
  dd_orientation orientation; /* how the stored pixels are shown */
  const uint8_t *chroma;      /* NV12 and P010: the chroma plane; null where it
                                 follows the luma at the same stride */
  ptrdiff_t chroma_stride;
  dd_yuv_matrix matrix;    /* NV12 and P010 */
  dd_chroma_siting siting; /* NV12 and P010 */
} dd_image_view;

/* Pixels a caller owns, to be written: a decoder's output, a rasteriser's
 * target. */
typedef struct dd_image_slice {
  uint8_t *pixels;
  ptrdiff_t stride;
  int32_t width;
  int32_t height;
  dd_pixel_format format;
  uint8_t *chroma; /* NV12 and P010: the chroma plane; null where it follows the
                      luma at the same stride */
  ptrdiff_t chroma_stride;
} dd_image_slice;

/* The slice's pixels as a view, upright, at full range and the default matrix:
 * set the rest as the producer says. */
static inline dd_image_view dd_image_slice_view(dd_image_slice s) {
  dd_image_view v;
  v.pixels = s.pixels;
  v.stride = s.stride;
  v.width = s.width;
  v.height = s.height;
  v.format = s.format;
  v.limited_range = false;
  v.orientation = DD_ORIENTATION_NONE;
  v.chroma = s.chroma;
  v.chroma_stride = s.chroma_stride;
  v.matrix = DD_YUV_DEFAULT;
  v.siting = DD_CHROMA_CENTRE;
  return v;
}

/* ---- Files
 * --------------------------------------------------------------------------------------------------
 */

/* A file read by position, through functions whoever opened it fills in, so a
   library never names a path or calls the system. There is no shared file
   pointer for one parser to move under another. */
typedef struct dd_file_reader {
  /* The file's length in bytes. */
  uint64_t (*size)(void *ctx);
  /* Reads into out from offset, writing how many bytes it read to *got: all of
     out, or fewer only at the end of the file. A failure is DD_IO, with *got
     what was read before it. */
  dd_status (*read_at)(void *ctx, uint64_t offset, dd_slice_u8 out,
                       size_t *got);
  void *ctx;
} dd_file_reader;

/* A file written by position. */
typedef struct dd_file_writer {
  /* Writes all of data at offset, growing the file as it needs. */
  dd_status (*write_at)(void *ctx, uint64_t offset, dd_view_u8 data);
  /* Sets the file's length, cutting it short or extending it with zeros. May be
   * null: the file cannot be resized. */
  dd_status (*resize)(void *ctx, uint64_t size);
  /* Makes what was written durable. May be null: there is nothing to make
   * durable. */
  dd_status (*flush)(void *ctx);
  void *ctx;
} dd_file_writer;

/* Exactly out.len bytes from offset: DD_TRUNCATED when the file ends first. */
static inline dd_status dd_file_read_exact(const dd_file_reader *f,
                                           uint64_t offset, dd_slice_u8 out) {
  size_t got = 0;
  dd_status s = f->read_at(f->ctx, offset, out, &got);
  if (s != DD_OK) {
    return s;
  }
  return got == out.len ? DD_OK : DD_TRUNCATED;
}

/* A read-only file over bytes the caller holds, which must outlive it; the
   reader's ctx is the view_file, which must not move while the reader is in
   use. */
typedef struct dd_view_file {
  dd_view_u8 bytes;
} dd_view_file;

static inline uint64_t dd_view_file_size(void *ctx) {
  return (uint64_t)((const dd_view_file *)ctx)->bytes.len;
}

static inline dd_status dd_view_file_read_at(void *ctx, uint64_t offset,
                                             dd_slice_u8 out, size_t *got) {
  const dd_view_file *f = (const dd_view_file *)ctx;
  size_t n = 0;
  if (offset < (uint64_t)f->bytes.len) {
    size_t at = (size_t)offset;
    n = f->bytes.len - at < out.len ? f->bytes.len - at : out.len;
    if (n != 0) {
      memcpy(out.p, f->bytes.p + at, n);
    }
  }
  *got = n;
  return DD_OK;
}

static inline dd_file_reader dd_view_file_reader(dd_view_file *f) {
  dd_file_reader r;
  r.size = dd_view_file_size;
  r.read_at = dd_view_file_read_at;
  r.ctx = f;
  return r;
}

/* A file in memory that can be read and written: over the caller's buffer,
   which it never grows, or growing in an arena, copying into a larger piece
   each time it must. Its reader's and writer's ctx is the memory_file, which
   must not move while they are in use. */
typedef struct dd_memory_file {
  uint8_t *p;
  size_t len;      /* the file's length */
  size_t cap;      /* what p holds */
  dd_arena *arena; /* where it grows; null: fixed, and a write past cap is
                      DD_TOO_SMALL */
} dd_memory_file;

/* Over buffer, its length starting at len (at most buffer.len). */
static inline void dd_memory_file_fixed(dd_memory_file *m, dd_slice_u8 buffer,
                                        size_t len) {
  m->p = buffer.p;
  m->cap = buffer.len;
  m->len = len <= buffer.len ? len : buffer.len;
  m->arena = NULL;
}

/* Empty, growing in arena, which must outlive it. */
static inline void dd_memory_file_growable(dd_memory_file *m, dd_arena *arena) {
  m->p = NULL;
  m->cap = 0;
  m->len = 0;
  m->arena = arena;
}

static inline dd_view_u8 dd_memory_file_bytes(const dd_memory_file *m) {
  return dd_view_u8_make(m->p, m->len);
}

static inline uint64_t dd_memory_file_size(void *ctx) {
  return (uint64_t)((const dd_memory_file *)ctx)->len;
}

static inline dd_status dd_memory_file_read_at(void *ctx, uint64_t offset,
                                               dd_slice_u8 out, size_t *got) {
  const dd_memory_file *m = (const dd_memory_file *)ctx;
  size_t n = 0;
  if (offset < (uint64_t)m->len) {
    size_t at = (size_t)offset;
    n = m->len - at < out.len ? m->len - at : out.len;
    if (n != 0) {
      memcpy(out.p, m->p + at, n);
    }
  }
  *got = n;
  return DD_OK;
}

/* Makes room for a length of need, zeroing what it adds past the old length. */
static inline dd_status dd_memory_file_reserve(dd_memory_file *m,
                                               uint64_t need) {
  size_t want;
  size_t cap;
  uint8_t *p;
  if ((uint64_t)(size_t)need != need) /* does not fit a size_t: no compare a
                                         64-bit target finds always false */
  {
    return DD_TOO_LARGE;
  }
  want = (size_t)need;
  if (want <= m->cap) {
    return DD_OK;
  }
  if (m->arena == NULL) {
    return DD_TOO_SMALL;
  }
  cap = m->cap < 256 ? (size_t)256 : m->cap;
  while (cap < want) {
    if (!dd_mul_size(cap, 2, &cap)) {
      cap = want;
    }
  }
  p = (uint8_t *)dd_arena_grow(m->arena, m->p, m->cap, cap, 8);
  if (p == NULL) {
    return m->arena->alloc != NULL ? DD_NO_MEMORY : DD_LIMIT;
  }
  m->p = p;
  m->cap = cap;
  return DD_OK;
}

static inline dd_status dd_memory_file_write_at(void *ctx, uint64_t offset,
                                                dd_view_u8 data) {
  dd_memory_file *m = (dd_memory_file *)ctx;
  uint64_t end = offset + (uint64_t)data.len;
  dd_status s;
  if (end < offset) {
    return DD_TOO_LARGE;
  }
  s = dd_memory_file_reserve(m, end);
  if (s != DD_OK) {
    return s;
  }
  if (offset > (uint64_t)m->len) {
    memset(m->p + m->len, 0, (size_t)offset - m->len);
  }
  if (data.len != 0) {
    memcpy(m->p + (size_t)offset, data.p, data.len);
  }
  if ((size_t)end > m->len) {
    m->len = (size_t)end;
  }
  return DD_OK;
}

static inline dd_status dd_memory_file_resize(void *ctx, uint64_t size) {
  dd_memory_file *m = (dd_memory_file *)ctx;
  dd_status s = dd_memory_file_reserve(m, size);
  if (s != DD_OK) {
    return s;
  }
  if ((size_t)size > m->len) {
    memset(m->p + m->len, 0, (size_t)size - m->len);
  }
  m->len = (size_t)size;
  return DD_OK;
}

static inline dd_file_reader dd_memory_file_reader(dd_memory_file *m) {
  dd_file_reader r;
  r.size = dd_memory_file_size;
  r.read_at = dd_memory_file_read_at;
  r.ctx = m;
  return r;
}

static inline dd_file_writer dd_memory_file_writer(dd_memory_file *m) {
  dd_file_writer w;
  w.write_at = dd_memory_file_write_at;
  w.resize = dd_memory_file_resize;
  w.flush = NULL;
  w.ctx = m;
  return w;
}

/* ---- Work over threads, and progress
 * ------------------------------------------------------------------------ */

/* One task of a dispatch: index is the task's, below the dispatch's count;
   worker, below the dispatcher's width, is the thread's, and no two tasks
   running at once share one, so per-worker scratch is indexed by it. */
typedef void dd_task_fn(void *ctx, size_t index, uint32_t worker);

/* How a library spreads work over threads without making one: the application
   fills it from its pool. run returns only once every task has finished, so
   nothing a task borrowed is gone when it runs. */
typedef struct dd_dispatch {
  void (*run)(void *ctx, size_t count, dd_task_fn *task, void *task_ctx);
  void *ctx;
  uint32_t width; /* how many tasks may run at once; at least 1 */
} dd_dispatch;

/* Runs every task through d, or in order on this thread when d is null or has
 * no run. */
static inline void dd_dispatch_run(const dd_dispatch *d, size_t count,
                                   dd_task_fn *task, void *task_ctx) {
  size_t i;
  if (d != NULL && d->run != NULL) {
    d->run(d->ctx, count, task, task_ctx);
    return;
  }
  for (i = 0; i < count; ++i) {
    task(task_ctx, i, 0);
  }
}

/* How many workers d's tasks may name: 1 when it runs on this thread alone. */
static inline uint32_t dd_dispatch_width(const dd_dispatch *d) {
  return d != NULL && d->run != NULL && d->width > 0 ? d->width : 1u;
}

/* Progress through long work, and the caller's way to stop it. */
typedef struct dd_progress {
  /* done of total so far (total 0: unknown); false asks the work to stop, and
   * the call returns DD_CANCELLED. */
  bool (*report)(void *ctx, uint64_t done, uint64_t total);
  void *ctx;
} dd_progress;

/* Reports through p, when it is not null; false when the caller asked to stop.
 */
static inline bool dd_progress_report(const dd_progress *p, uint64_t done,
                                      uint64_t total) {
  return p == NULL || p->report == NULL || p->report(p->ctx, done, total);
}

#ifdef __cplusplus
}
#endif

#elif DD_H != 4
#error "dd.h: two versions in one build"
#endif
