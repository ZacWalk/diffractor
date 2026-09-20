/* dd_test.h - the C test runner every repository's tests share.
   Copyright 2026  Zac Walker
   SPDX-License-Identifier: MPL-2.0

   Its master is in the dd repository, beside dd.h; every repository vendors an
   identical copy at tests/dd_test.h, checked by its dd-h test. It is a test
   program's own code: it reads fixtures with stdio and takes its memory from
   malloc, which no library does.

   A test is a function of a dd_test*; a suite is a static array of named cases;
   main hands the suites to dd_test_main, which runs those the command line
   names, printing a line before each test and one after:

       RUN   scan.jpeg_exif
       PASS  scan.jpeg_exif (14 checks)
       RUN   scan.png_text
       FAIL  scan.png_text: scan_tests.c:88: expected 3, got 2 (result.count)
       RUN   kernels.avx2
       SKIP  kernels.avx2: no AVX2 here

   then a summary, and exits non-zero when any failed. Every test gets its own
   tally - an allocator over malloc that counts what is live - and fails if it
   ends with anything live, frees what it did not allocate, or checks nothing.

   Arguments: name patterns (* and ?, case-insensitive, against "suite.case";
   none runs all), --data DIR (where fixtures are), --out DIR (where a test may
   write what it made, for a person to look at), --list; "--" ends them, and
   what follows is the program's own (a child process's mode, say).

   A test that crashes ends the run with a report on stderr:

       RUN   scan.png_text
       fault: exception 0xc0000005 (access violation) at 0x00007ff6a1b2c3d4
       access: read 0x0000000000000010
       case: scan.png_text
         at png_text_read (C:\src\scan\png_text.c:42)
         at scan_png (C:\src\scan\scan.c:118)
       dump: C:\build\out\scan-tests-crash-4242.dmp

   On Windows the frames are named from the program's PDB, the minidump goes
   into --out (or beside the program), and the run ends with the exception's
   code; an abort, an invalid parameter to the C runtime and a failed check of
   the Debug C runtime end it with 3. On Linux and macOS each frame is printed
   as backtrace_symbols_fd prints it - module(+offset) [address], for addr2line
   - and the run ends by the signal. Under a sanitizer only aborts are caught:
   the sanitizer reports a fault better. A crash that no handler sees leaves the
   RUN line last: a fast fail, and on Linux and macOS a stack overflow, but for
   one on the main thread where main's file can see sigaltstack, which strict
   C17 hides on Linux. The handlers need the system's headers, so each test
   program's file with main ends with their definitions:

       #define DD_TEST_MAIN 1
       #include "dd_test.h"

   The check macros are the only macros, but for that switch: like a base's
   XX_CHECK, they pass the expression's text and its place. */

#ifndef DD_TEST_H
#define DD_TEST_H 3

#include "dd.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- The tally
 * ----------------------------------------------------------------------------------------------
 */

/* An allocator over malloc that counts what is live, checks every free against
   its allocation, and refuses the allocation it is told to. Each block carries
   a header of its own, which a production allocator does not need. */
typedef struct dd_tally_block {
  struct dd_tally_block *next;
  struct dd_tally_block *prev;
  uint64_t size;
  uint64_t magic;
} dd_tally_block;

typedef struct dd_tally {
  dd_allocator alloc;  /* pass this */
  uint64_t asked;      /* allocations asked for, refused ones included */
  uint64_t live_count; /* allocations not yet freed */
  uint64_t live_bytes;
  uint64_t peak_bytes;
  uint64_t refuse_at; /* the value of asked to refuse; 0: refuse none */
  uint64_t refused;   /* allocations refused */
  uint64_t bad_frees; /* frees of a pointer or a size that was not allocated:
                         kept, not freed */
  dd_tally_block *live;
  /* For a test whose calls allocate on other threads: called around every
     count, with lock_ctx - a mutex of the test's own, from sys say. Null, as
     dd_tally_init leaves them: one thread. */
  void (*lock)(void *ctx);
  void (*unlock)(void *ctx);
  void *lock_ctx;
} dd_tally;

enum { DD_TALLY_MAGIC = 0x6464746C };

static inline void dd_tally_enter(dd_tally *t) {
  if (t->lock != NULL) {
    t->lock(t->lock_ctx);
  }
}

static inline void dd_tally_leave(dd_tally *t) {
  if (t->unlock != NULL) {
    t->unlock(t->lock_ctx);
  }
}

static inline void *dd_tally_alloc(void *ctx, size_t size) {
  dd_tally *t = (dd_tally *)ctx;
  dd_tally_block *block;
  size_t total;
  bool refuse;
  dd_tally_enter(t);
  t->asked += 1;
  refuse = t->refuse_at != 0 && t->asked == t->refuse_at;
  if (refuse) {
    t->refused += 1;
  }
  dd_tally_leave(t);
  if (refuse || !dd_add_size(size, sizeof(dd_tally_block), &total)) {
    return NULL;
  }
  block = (dd_tally_block *)malloc(total);
  if (block == NULL) {
    return NULL;
  }
  dd_tally_enter(t);
  block->prev = NULL;
  block->next = t->live;
  block->size = (uint64_t)size;
  block->magic = DD_TALLY_MAGIC;
  if (block->next != NULL) {
    block->next->prev = block;
  }
  t->live = block;
  t->live_count += 1;
  t->live_bytes += (uint64_t)size;
  if (t->live_bytes > t->peak_bytes) {
    t->peak_bytes = t->live_bytes;
  }
  dd_tally_leave(t);
  void *result = block + 1;
  memset(result, 0xCD, size);
  return result;
}

static inline void dd_tally_free(void *ctx, void *p, size_t size) {
  dd_tally *t = (dd_tally *)ctx;
  dd_tally_block *block;
  if (p == NULL) {
    return;
  }
  dd_tally_enter(t);
  for (block = t->live; block != NULL && block + 1 != p; block = block->next) {
  }
  if (block == NULL || block->magic != DD_TALLY_MAGIC ||
      block->size != (uint64_t)size || t->live_count == 0) {
    t->bad_frees += 1;
    dd_tally_leave(t);
    return;
  }
  if (block->prev != NULL) {
    block->prev->next = block->next;
  } else {
    t->live = block->next;
  }
  if (block->next != NULL) {
    block->next->prev = block->prev;
  }
  t->live_count -= 1;
  t->live_bytes -= (uint64_t)size;
  block->magic = 0;
  dd_tally_leave(t);
  memset(p, 0xDD, size);
  free(block);
}

static inline void dd_tally_init(dd_tally *t) {
  memset(t, 0, sizeof *t);
  t->alloc.alloc = dd_tally_alloc;
  t->alloc.free = dd_tally_free;
  t->alloc.ctx = t;
}

/* Refuses the n-th allocation from now (1: the next). */
static inline void dd_tally_refuse_nth(dd_tally *t, uint64_t n) {
  t->refuse_at = n != 0 ? t->asked + n : 0;
}

/* ---- Tests
 * --------------------------------------------------------------------------------------------------
 */

typedef struct dd_test_held {
  struct dd_test_held *next;
  size_t len;
  /* the bytes follow */
} dd_test_held;

typedef struct dd_test {
  const char *suite;
  const char *name;
  dd_tally tally; /* the test's own */
  const dd_allocator
      *alloc; /* &tally.alloc: give it to everything the test calls */
  uint64_t checks;
  uint32_t failures;
  bool skipped;
  char message[1024]; /* the first failure, or why it was skipped */
  const char *data_dir;
  const char *out_dir;
  dd_test_held *fixtures;
} dd_test;

typedef void dd_test_fn(dd_test *t);

typedef struct dd_test_case {
  const char *name;
  dd_test_fn *run;
} dd_test_case;

typedef struct dd_test_suite {
  const char *name;
  const dd_test_case *cases;
  size_t count;
} dd_test_suite;

/* The file name of path, without its folders. */
static inline const char *dd_test_leaf(const char *path) {
  const char *leaf = path;
  const char *p;
  for (p = path; *p != '\0'; ++p) {
    if (*p == '/' || *p == '\\') {
      leaf = p + 1;
    }
  }
  return leaf;
}

/* Records a failure: the first one's words are kept. Always false. */
static inline bool dd_test_failed_at(dd_test *t, const char *file, int line,
                                     const char *what) {
  if (t->failures == 0) {
    (void)snprintf(t->message, sizeof t->message, "%s:%d: %s",
                   dd_test_leaf(file), line, what);
  }
  t->failures += 1;
  return false;
}

/* Marks the test skipped, with why: it neither passes nor fails. */
static inline void dd_test_skip(dd_test *t, const char *reason) {
  if (t->skipped || t->failures != 0) {
    return;
  }
  t->skipped = true;
  (void)snprintf(t->message, sizeof t->message, "%s", reason);
}

/* A line of the test's own, printed under its result. */
static inline void dd_test_note(dd_test *t, const char *text) {
  (void)t;
  (void)printf("      %s\n", text);
}

/* Counts a failure; true for the test's first, whose words the caller writes
 * into t->message. */
static inline bool dd_test_first_failure(dd_test *t) {
  t->failures += 1;
  return t->failures == 1;
}

/* The checks format straight into t->message and return a literal false, so
   they need no large frame and the compiler sees `if (!DD_EXPECT(t, p != NULL))
   return;` guard p. */
static inline bool dd_test_expect(dd_test *t, bool ok, const char *text,
                                  const char *file, int line) {
  t->checks += 1;
  if (ok) {
    return true;
  }
  if (dd_test_first_failure(t)) {
    (void)snprintf(t->message, sizeof t->message, "%s:%d: %s",
                   dd_test_leaf(file), line, text);
  }
  return false;
}

static inline bool dd_test_expect_u64(dd_test *t, uint64_t expected,
                                      uint64_t actual, const char *text,
                                      const char *file, int line) {
  t->checks += 1;
  if (expected == actual) {
    return true;
  }
  if (dd_test_first_failure(t)) {
    (void)snprintf(t->message, sizeof t->message,
                   "%s:%d: expected %" PRIu64 ", got %" PRIu64 " (%s)",
                   dd_test_leaf(file), line, expected, actual, text);
  }
  return false;
}

static inline bool dd_test_expect_i64(dd_test *t, int64_t expected,
                                      int64_t actual, const char *text,
                                      const char *file, int line) {
  t->checks += 1;
  if (expected == actual) {
    return true;
  }
  if (dd_test_first_failure(t)) {
    (void)snprintf(t->message, sizeof t->message,
                   "%s:%d: expected %" PRId64 ", got %" PRId64 " (%s)",
                   dd_test_leaf(file), line, expected, actual, text);
  }
  return false;
}

static inline bool dd_test_expect_near(dd_test *t, double expected,
                                       double actual, double tolerance,
                                       const char *text, const char *file,
                                       int line) {
  t->checks += 1;
  /* Compare equal infinities without subtracting them. */
  if (expected == actual ||
      (expected > actual ? expected - actual : actual - expected) <=
          tolerance) {
    return true;
  }
  if (dd_test_first_failure(t)) {
    (void)snprintf(t->message, sizeof t->message,
                   "%s:%d: expected %.9g within %.3g, got %.9g (%s)",
                   dd_test_leaf(file), line, expected, tolerance, actual, text);
  }
  return false;
}

static inline bool dd_test_expect_status(dd_test *t, dd_status expected,
                                         dd_status actual, const char *text,
                                         const char *file, int line) {
  dd_string e = dd_status_name(expected);
  dd_string a = dd_status_name(actual);
  t->checks += 1;
  if (expected == actual) {
    return true;
  }
  if (dd_test_first_failure(t)) {
    (void)snprintf(t->message, sizeof t->message,
                   "%s:%d: expected %.*s, got %.*s (%s)", dd_test_leaf(file),
                   line, (int)e.len, (const char *)e.p, (int)a.len,
                   (const char *)a.p, text);
  }
  return false;
}

static inline bool dd_test_expect_str(dd_test *t, const char *expected,
                                      dd_string actual, const char *text,
                                      const char *file, int line) {
  dd_string e = dd_string_cstr(expected);
  size_t shown = actual.len < 200 ? actual.len : 200;
  size_t shown_e = e.len < 200 ? e.len : 200;
  t->checks += 1;
  if (dd_string_eq(e, actual)) {
    return true;
  }
  /* both sides cut to 200 bytes, so the message fits whatever a test compares
   */
  if (dd_test_first_failure(t)) {
    (void)snprintf(t->message, sizeof t->message,
                   "%s:%d: expected \"%.*s\"%s, got \"%.*s\"%s (%s)",
                   dd_test_leaf(file), line, (int)shown_e, expected,
                   shown_e < e.len ? "..." : "", (int)shown,
                   actual.p != NULL ? (const char *)actual.p : "",
                   shown < actual.len ? "..." : "", text);
  }
  return false;
}

static inline bool dd_test_expect_bytes(dd_test *t, dd_view_u8 expected,
                                        dd_view_u8 actual, const char *text,
                                        const char *file, int line) {
  size_t i;
  size_t n = expected.len < actual.len ? expected.len : actual.len;
  t->checks += 1;
  if (dd_view_u8_eq(expected, actual)) {
    return true;
  }
  for (i = 0; i < n && expected.p[i] == actual.p[i]; ++i) {
  }
  if (!dd_test_first_failure(t)) {
    return false;
  }
  if (i < n) {
    (void)snprintf(
        t->message, sizeof t->message,
        "%s:%d: bytes differ at %zu of %zu: expected 0x%02x, got 0x%02x (%s)",
        dd_test_leaf(file), line, i, expected.len, (unsigned int)expected.p[i],
        (unsigned int)actual.p[i], text);
  } else {
    (void)snprintf(t->message, sizeof t->message,
                   "%s:%d: expected %zu bytes, got %zu (%s)",
                   dd_test_leaf(file), line, expected.len, actual.len, text);
  }
  return false;
}

/* Each is true when the check passed, so a test can stop: if (!DD_EXPECT(t, p
 * != NULL)) return; */
#define DD_EXPECT(t, condition)                                                \
  dd_test_expect((t), (condition), #condition, __FILE__, __LINE__)
#define DD_EXPECT_EQ_U64(t, expected, actual)                                  \
  dd_test_expect_u64((t), (expected), (actual), #actual, __FILE__, __LINE__)
#define DD_EXPECT_EQ_I64(t, expected, actual)                                  \
  dd_test_expect_i64((t), (expected), (actual), #actual, __FILE__, __LINE__)
#define DD_EXPECT_NEAR(t, expected, actual, tolerance)                         \
  dd_test_expect_near((t), (expected), (actual), (tolerance), #actual,         \
                      __FILE__, __LINE__)
#define DD_EXPECT_STATUS(t, expected, actual)                                  \
  dd_test_expect_status((t), (expected), (actual), #actual, __FILE__, __LINE__)
#define DD_EXPECT_OK(t, actual)                                                \
  dd_test_expect_status((t), DD_OK, (actual), #actual, __FILE__, __LINE__)
#define DD_EXPECT_STR(t, expected, actual)                                     \
  dd_test_expect_str((t), (expected), (actual), #actual, __FILE__, __LINE__)
#define DD_EXPECT_BYTES(t, expected, actual)                                   \
  dd_test_expect_bytes((t), (expected), (actual), #actual, __FILE__, __LINE__)

/* ---- Fixtures and output
 * ------------------------------------------------------------------------------------
 */

static inline FILE *dd_test_open(const char *path, const char *mode) {
#if defined(_MSC_VER)
  FILE *f = NULL;
  return fopen_s(&f, path, mode) == 0 ? f : NULL;
#else
  return fopen(path, mode);
#endif
}

/* The bytes of the fixture name, in the data folder, read whole; empty, with
   the test failed, when it cannot be read. They live until the test ends, and
   are not counted by its tally. */
static inline dd_view_u8 dd_test_fixture(dd_test *t, const char *name) {
  char path[4096];
  char what[600];
  FILE *f;
  dd_test_held *fx = NULL;
  size_t cap = 0;
  size_t len = 0;
  if (t->data_dir == NULL) {
    (void)snprintf(what, sizeof what, "fixture %s: no --data folder was given",
                   name);
    dd_test_failed_at(t, __FILE__, __LINE__, what);
    return dd_view_u8_make(NULL, 0);
  }
  if ((size_t)snprintf(path, sizeof path, "%s/%s", t->data_dir, name) >=
      sizeof path) {
    dd_test_failed_at(t, __FILE__, __LINE__, "fixture path does not fit");
    return dd_view_u8_make(NULL, 0);
  }
  f = dd_test_open(path, "rb");
  if (f == NULL) {
    (void)snprintf(what, sizeof what, "fixture %s: cannot open it in %s", name,
                   t->data_dir);
    dd_test_failed_at(t, __FILE__, __LINE__, what);
    return dd_view_u8_make(NULL, 0);
  }
  for (;;) {
    size_t got;
    if (fx == NULL || len == cap) {
      size_t grown;
      if (cap == 0) {
        grown = (size_t)65536;
      } else if (!dd_mul_size(cap, 2, &grown)) {
        free(fx);
        (void)fclose(f);
        dd_test_failed_at(t, __FILE__, __LINE__, "fixture: too large");
        return dd_view_u8_make(NULL, 0);
      }
      dd_test_held *bigger =
          (dd_test_held *)realloc(fx, sizeof(dd_test_held) + grown);
      if (bigger == NULL) {
        free(fx);
        (void)fclose(f);
        dd_test_failed_at(t, __FILE__, __LINE__, "fixture: out of memory");
        return dd_view_u8_make(NULL, 0);
      }
      fx = bigger;
      cap = grown;
    }
    got = fread((uint8_t *)(fx + 1) + len, 1, cap - len, f);
    len += got;
    if (got == 0) {
      break;
    }
  }
  if (ferror(f) != 0) {
    free(fx);
    (void)fclose(f);
    dd_test_failed_at(t, __FILE__, __LINE__, "fixture: read failed");
    return dd_view_u8_make(NULL, 0);
  }
  if (fclose(f) != 0) {
    free(fx);
    dd_test_failed_at(t, __FILE__, __LINE__, "fixture: close failed");
    return dd_view_u8_make(NULL, 0);
  }
  fx->len = len;
  fx->next = t->fixtures;
  t->fixtures = fx;
  return dd_view_u8_make((const uint8_t *)(fx + 1), len);
}

/* Gives back the fixtures a test read, once it has ended: what dd_test_main
   does after each test, for a program that runs its tests itself. */
static inline void dd_test_release_fixtures(dd_test *t) {
  while (t->fixtures != NULL) {
    dd_test_held *next = t->fixtures->next;
    free(t->fixtures);
    t->fixtures = next;
  }
}

/* Writes bytes as name in the --out folder, when one was given, for a person to
 * look at; false when it could not. */
static inline bool dd_test_write_output(dd_test *t, const char *name,
                                        dd_view_u8 bytes) {
  char path[4096];
  FILE *f;
  bool ok;
  if (t->out_dir == NULL) {
    return true;
  }
  if ((size_t)snprintf(path, sizeof path, "%s/%s", t->out_dir, name) >=
      sizeof path) {
    return false;
  }
  f = dd_test_open(path, "wb");
  if (f == NULL) {
    return false;
  }
  ok = bytes.len == 0 || fwrite(bytes.p, 1, bytes.len, f) == bytes.len;
  return fclose(f) == 0 && ok;
}

/* ---- Allocation failure
 * -------------------------------------------------------------------------------------
 */

/* A call that allocates, for dd_test_refuse_each: it runs with alloc, returns
   the call's status, and leaves nothing live whether it succeeds or fails. */
typedef dd_status dd_test_alloc_fn(dd_test *t, const dd_allocator *alloc,
                                   void *ctx);

/* Runs fn once, which must succeed, counting its allocations; then once for
   each of them, refusing it, which must fail with a status other than DD_OK and
   leave nothing live. Past 512 allocations, 256 spread across them are refused.
 */
static inline void dd_test_refuse_each(dd_test *t, dd_test_alloc_fn *fn,
                                       void *ctx) {
  char what[256];
  uint64_t before = t->tally.asked;
  uint64_t live = t->tally.live_count;
  uint64_t n;
  uint64_t samples;
  uint64_t sample;
  dd_status status = fn(t, t->alloc, ctx);
  if (!dd_test_expect_status(t, DD_OK, status, "the call, with nothing refused",
                             __FILE__, __LINE__)) {
    return;
  }
  n = t->tally.asked - before;
  if (t->tally.live_count != live) {
    (void)snprintf(what, sizeof what,
                   "changed live allocations from %" PRIu64 " to %" PRIu64
                   " on the unrefused call",
                   live, t->tally.live_count);
    dd_test_failed_at(t, __FILE__, __LINE__, what);
    return;
  }
  samples = n > 512 ? 256 : n;
  for (sample = 0; sample < samples; ++sample) {
    const uint64_t i = n <= 512
                           ? sample + 1
                           : UINT64_C(1) + (sample * (n - 1) / (samples - 1));
    dd_tally_refuse_nth(&t->tally, i);
    status = fn(t, t->alloc, ctx);
    t->tally.refuse_at = 0;
    t->checks += 1;
    if (status == DD_OK) {
      (void)snprintf(
          what, sizeof what,
          "succeeded with allocation %" PRIu64 " of %" PRIu64 " refused", i, n);
      dd_test_failed_at(t, __FILE__, __LINE__, what);
      return;
    }
    if (t->tally.live_count != live) {
      (void)snprintf(what, sizeof what,
                     "changed live allocations from %" PRIu64 " to %" PRIu64
                     " with allocation %" PRIu64 " of %" PRIu64 " refused",
                     live, t->tally.live_count, i, n);
      dd_test_failed_at(t, __FILE__, __LINE__, what);
      return;
    }
  }
}

/* ---- Crashes
 * ------------------------------------------------------------------------------------------------
 */

/* The crash reporter, defined where a test program's main file includes
   dd_test.h with DD_TEST_MAIN. dd_test_main installs it and names each case to
   it; a runner of a program's own does the same. */

/* Installs the handlers, once; dumps go into dir, or beside the program when it
   is null or not a folder. Installing again changes only where dumps go. */
void dd_test_crash_install(const char *dir);

/* Names the case a crash is reported in: "suite.case", copied; null for none.
 */
void dd_test_crash_case(const char *name);

/* Prints "  at ..." on stderr for a code address a stack capture returned: a
   test's report of where something was allocated, say. */
void dd_test_crash_print_frame(const void *pc);

/* ---- Running
 * ------------------------------------------------------------------------------------------------
 */

static inline char dd_test_lower(char c) {
  return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

/* Whether name matches pattern: * any run, ? any one character, the rest
 * case-insensitive. */
static inline bool dd_test_matches(const char *pattern, const char *name) {
  const char *star = NULL;
  const char *resume = NULL;
  while (*name != '\0') {
    if (*pattern == '*') {
      star = pattern++;
      resume = name;
    } else if (*pattern == '?' ||
               (*pattern != '\0' &&
                dd_test_lower(*pattern) == dd_test_lower(*name))) {
      ++pattern;
      ++name;
    } else if (star != NULL) {
      pattern = star + 1;
      name = ++resume;
    } else {
      return false;
    }
  }
  while (*pattern == '*') {
    ++pattern;
  }
  return *pattern == '\0';
}

static inline bool dd_test_selected(int argc, char **argv, const char *full) {
  int i;
  bool any = false;
  for (i = 1; i < argc; ++i) {
    if (strcmp(argv[i], "--") == 0) {
      break;
    }
    if (argv[i][0] == '-' && argv[i][1] == '-') {
      if (strcmp(argv[i], "--data") == 0 || strcmp(argv[i], "--out") == 0) {
        ++i;
      }
      continue;
    }
    any = true;
    if (dd_test_matches(argv[i], full)) {
      return true;
    }
  }
  return !any;
}

static inline const char *dd_test_option(int argc, char **argv,
                                         const char *option) {
  int i;
  for (i = 1; i + 1 < argc && strcmp(argv[i], "--") != 0; ++i) {
    if (strcmp(argv[i], option) == 0) {
      return argv[i + 1];
    }
  }
  return NULL;
}

static inline bool dd_test_flag(int argc, char **argv, const char *flag) {
  int i;
  for (i = 1; i < argc && strcmp(argv[i], "--") != 0; ++i) {
    if (strcmp(argv[i], flag) == 0) {
      return true;
    }
  }
  return false;
}

/* Runs the suites' cases the command line selects, printing a line for each and
   a summary; 0 when none failed and at least one ran or was skipped. The suites
   are listed by address, so a main lists suites other files define: static
   const dd_test_suite* const suites[] = {&scan_suite, &decode_suite}; */
static inline int dd_test_main(int argc, char **argv,
                               const dd_test_suite *const *suites,
                               size_t suite_count) {
  const char *data_dir = dd_test_option(argc, argv, "--data");
  const char *out_dir = dd_test_option(argc, argv, "--out");
  bool list = dd_test_flag(argc, argv, "--list");
  uint64_t run = 0;
  uint64_t failed = 0;
  uint64_t skipped = 0;
  uint64_t checks = 0;
  size_t s;
  size_t c;
  dd_test_crash_install(out_dir);
  for (s = 0; s < suite_count; ++s) {
    for (c = 0; c < suites[s]->count; ++c) {
      char full[512];
      dd_test t;
      (void)snprintf(full, sizeof full, "%s.%s", suites[s]->name,
                     suites[s]->cases[c].name);
      if (!dd_test_selected(argc, argv, full)) {
        continue;
      }
      if (list) {
        (void)printf("%s\n", full);
        continue;
      }
      memset(&t, 0, sizeof t);
      t.suite = suites[s]->name;
      t.name = suites[s]->cases[c].name;
      dd_tally_init(&t.tally);
      t.alloc = &t.tally.alloc;
      t.data_dir = data_dir;
      t.out_dir = out_dir;
      /* Flushed first, so the last line of a run a crash ends names the case.
       */
      (void)printf("RUN   %s\n", full);
      (void)fflush(stdout);
      dd_test_crash_case(full);
      suites[s]->cases[c].run(&t);
      dd_test_release_fixtures(&t);
      if (t.failures == 0) {
        char what[256];
        if (t.tally.live_count != 0) {
          (void)snprintf(what, sizeof what,
                         "leaked %" PRIu64 " bytes in %" PRIu64 " allocations",
                         t.tally.live_bytes, t.tally.live_count);
          dd_test_failed_at(&t, __FILE__, __LINE__, what);
        } else if (t.tally.bad_frees != 0) {
          (void)snprintf(what, sizeof what,
                         "%" PRIu64 " frees of memory the tally did not give",
                         t.tally.bad_frees);
          dd_test_failed_at(&t, __FILE__, __LINE__, what);
        } else if (t.checks == 0 && !t.skipped) {
          dd_test_failed_at(&t, __FILE__, __LINE__, "checked nothing");
        }
      }
      ++run;
      checks += t.checks;
      if (t.failures != 0) {
        ++failed;
        (void)printf("FAIL  %s: %s\n", full, t.message);
      } else if (t.skipped) {
        ++skipped;
        (void)printf("SKIP  %s: %s\n", full, t.message);
      } else {
        (void)printf("PASS  %s (%" PRIu64 " checks)\n", full, t.checks);
      }
      (void)fflush(stdout);
      dd_test_crash_case(NULL);
    }
  }
  if (list) {
    return 0;
  }
  (void)printf("\n%" PRIu64 " tests, %" PRIu64 " failed, %" PRIu64
               " skipped, %" PRIu64 " checks\n",
               run, failed, skipped, checks);
  if (run == 0) {
    (void)printf("no test matches\n");
  }
  return failed == 0 && run > 0 ? 0 : 1;
}

#ifdef __cplusplus
}
#endif

#elif DD_TEST_H != 3
#error "dd_test.h: two versions in one build"
#endif

/* ---- The crash reporter's definitions
 * ----------------------------------------------------------------------- */

/* Compiled once a program, where its main file ends with DD_TEST_MAIN: the
   system's headers they need come last, so their macros reach none of that
   file's code. Nothing here allocates or formats with the C library, which a
   crash may have left locked: a report is built into a line of its own and
   written with the system's calls. */
#if defined(DD_TEST_MAIN) && !defined(DD_TEST_MAIN_DONE)
#define DD_TEST_MAIN_DONE 1

#if defined(__cplusplus)
#error "dd_test.h: define DD_TEST_MAIN in a C file"
#endif

typedef struct dd_test_crash_text {
  char p[2048];
  size_t len;
} dd_test_crash_text;

/* Writes s, a whole line or part of one, to stderr. */
static void dd_test_crash_say(const char *s);

static inline void dd_test_crash_add(dd_test_crash_text *text, const char *s) {
  while (s != NULL && *s != '\0' && text->len + 1 < sizeof text->p) {
    text->p[text->len++] = *s++;
  }
  text->p[text->len] = '\0';
}

/* v in lowercase hex, at least digits of it. */
static inline void dd_test_crash_add_hex(dd_test_crash_text *text, uint64_t v,
                                         unsigned digits) {
  char reversed[16];
  unsigned n = 0;
  do {
    reversed[n++] = "0123456789abcdef"[v & 15u];
    v >>= 4;
  } while ((v != 0 || n < digits) && n < sizeof reversed);
  while (n > 0 && text->len + 1 < sizeof text->p) {
    text->p[text->len++] = reversed[--n];
  }
  text->p[text->len] = '\0';
}

static inline void dd_test_crash_add_dec(dd_test_crash_text *text, uint64_t v) {
  char reversed[20];
  unsigned n = 0;
  do {
    reversed[n++] = "0123456789"[v % 10u];
    v /= 10u;
  } while (v != 0 && n < sizeof reversed);
  while (n > 0 && text->len + 1 < sizeof text->p) {
    text->p[text->len++] = reversed[--n];
  }
  text->p[text->len] = '\0';
}

static inline void dd_test_crash_emit(dd_test_crash_text *text) {
  dd_test_crash_say(text->p);
  text->len = 0;
  text->p[0] = '\0';
}

static inline void dd_test_crash_copy(char *out, size_t cap, const char *s) {
  size_t i = 0;
  while (s != NULL && s[i] != '\0' && i + 1 < cap) {
    out[i] = s[i];
    ++i;
  }
  out[i] = '\0';
}

#if defined(_WIN32)

#if !defined(WIN32_LEAN_AND_MEAN)
#define WIN32_LEAN_AND_MEAN 1
#endif
#if !defined(NOMINMAX)
#define NOMINMAX 1
#endif
#include <windows.h>

#include <crtdbg.h>
#include <dbghelp.h>
#include <signal.h>
#include <stdlib.h>
#if defined(_MSC_VER)
#pragma comment(lib, "dbghelp")
#endif

/* A crash is handed to a thread of the reporter's own, which has the stack a
   walk, the symbols and a minidump take when the crashing thread's has
   overflowed; the crashing thread waits for it, then ends the process. */
typedef struct dd_test_crash_state {
  CONTEXT context;    /* the walk's copy of the crash's registers */
  char names[2][512]; /* the case running: the next is written to the one not
                         current, then published */
  volatile LONG name_index; /* which of names is current */
  volatile LONG owner; /* the thread whose crash is reported; 0 until one is */
  volatile LONG dbghelp_owner; /* the thread using dbghelp, which is not
                                  thread-safe; 0 for none */
  bool installed;
  bool symbols_tried;
  bool symbols;
  bool real; /* raised by the system, rather than made for an abort or a report
                of the CRT's */
  HANDLE process; /* this process, as dbghelp's key: a handle of the reporter's
                     own */
  HANDLE thread;  /* the reporter */
  DWORD thread_id;
  HANDLE wake;
  HANDLE done;
  EXCEPTION_POINTERS *pointers; /* the crash, on the stack of the thread that
                                   waits for its report */
  DWORD crashed_thread;
  DWORD exit_code;
  char what[1024];         /* a crash the system did not raise: what it was */
  wchar_t exe_dir[1024];   /* where the program and its PDB are */
  wchar_t dump_path[1200]; /* empty: no dump */
  char dump_path_utf8[3600];
} dd_test_crash_state;

static dd_test_crash_state dd_test_reporter;

static void dd_test_crash_say(const char *s) {
  const HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
  size_t left = strlen(s);
  bool ok = err != NULL && err != INVALID_HANDLE_VALUE;
  while (ok && left > 0) {
    DWORD wrote = 0;
    ok = WriteFile(err, s, left > 65536 ? 65536u : (DWORD)left, &wrote, NULL) !=
             FALSE &&
         wrote != 0;
    s += wrote;
    left -= wrote;
  }
  if (!ok) {
    OutputDebugStringA(s);
  }
}

static void dd_test_crash_add_wide(dd_test_crash_text *text, const wchar_t *s) {
  char utf8[1024];
  size_t i;
  if (WideCharToMultiByte(CP_UTF8, 0, s, -1, utf8, (int)sizeof utf8, NULL,
                          NULL) > 0) {
    utf8[sizeof utf8 - 1] = '\0';
    dd_test_crash_add(text, utf8);
    return;
  }
  /* Too long for the line: as much of it as ASCII spells. */
  for (i = 0; s[i] != L'\0' && i + 1 < sizeof utf8; ++i) {
    utf8[i] = s[i] < 128 ? (char)s[i] : '?';
  }
  utf8[i] = '\0';
  dd_test_crash_add(text, utf8);
}

/* Appends n characters of s, fewer at its end, to out of cap: false if they do
 * not fit. */
static bool dd_test_crash_wide_add(wchar_t *out, size_t cap, size_t *len,
                                   const wchar_t *s, size_t n) {
  size_t i;
  for (i = 0; i < n && s[i] != L'\0'; ++i) {
    if (*len + 1 >= cap) {
      return false;
    }
    out[(*len)++] = s[i];
  }
  out[*len] = L'\0';
  return true;
}

/* Names the dump: <dir>\<program>-crash-<pid>.dmp, dir being the folder asked
   for, or the program's own when it is none or not a folder. */
static void dd_test_crash_name_dump(const char *dir) {
  dd_test_crash_state *r = &dd_test_reporter;
  wchar_t exe[1024];
  wchar_t asked[1024];
  wchar_t folder[1024];
  wchar_t pid[16];
  size_t slash = 0;
  size_t dot = 0;
  size_t len = 0;
  size_t i;
  DWORD id = GetCurrentProcessId();
  const DWORD n = GetModuleFileNameW(NULL, exe, 1024);
  bool ok;
  r->dump_path[0] = L'\0';
  r->dump_path_utf8[0] = '\0';
  if (n == 0 || n >= 1024) {
    r->exe_dir[0] = L'\0';
    return;
  }
  for (i = 0; i < n; ++i) {
    if (exe[i] == L'\\' || exe[i] == L'/') {
      slash = i;
    } else if (exe[i] == L'.') {
      dot = i;
    }
  }
  if (dot <= slash) {
    dot = n;
  }
  (void)dd_test_crash_wide_add(
      r->exe_dir, sizeof r->exe_dir / sizeof r->exe_dir[0], &len, exe, slash);
  folder[0] = L'\0';
  if (dir != NULL && dir[0] != '\0' &&
      MultiByteToWideChar(CP_UTF8, 0, dir, -1, asked, 1024) > 0) {
    const DWORD full = GetFullPathNameW(asked, 1024, folder, NULL);
    const DWORD attributes = full > 0 && full < 1024
                                 ? GetFileAttributesW(folder)
                                 : INVALID_FILE_ATTRIBUTES;
    if (attributes == INVALID_FILE_ATTRIBUTES ||
        (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
      folder[0] = L'\0';
    }
  }
  i = sizeof pid / sizeof pid[0] - 1;
  pid[i] = L'\0';
  do {
    pid[--i] = (wchar_t)(L'0' + id % 10u);
    id /= 10u;
  } while (id != 0 && i > 0);
  len = 0;
  ok = dd_test_crash_wide_add(
           r->dump_path, sizeof r->dump_path / sizeof r->dump_path[0], &len,
           folder[0] != L'\0' ? folder : r->exe_dir, 1024) &&
       dd_test_crash_wide_add(r->dump_path,
                              sizeof r->dump_path / sizeof r->dump_path[0],
                              &len, L"\\", 1) &&
       dd_test_crash_wide_add(r->dump_path,
                              sizeof r->dump_path / sizeof r->dump_path[0],
                              &len, exe + slash + 1, dot - slash - 1) &&
       dd_test_crash_wide_add(r->dump_path,
                              sizeof r->dump_path / sizeof r->dump_path[0],
                              &len, L"-crash-", 7) &&
       dd_test_crash_wide_add(r->dump_path,
                              sizeof r->dump_path / sizeof r->dump_path[0],
                              &len, pid + i, 16) &&
       dd_test_crash_wide_add(r->dump_path,
                              sizeof r->dump_path / sizeof r->dump_path[0],
                              &len, L".dmp", 4) &&
       WideCharToMultiByte(CP_UTF8, 0, r->dump_path, -1, r->dump_path_utf8,
                           (int)sizeof r->dump_path_utf8, NULL, NULL) > 0;
  if (!ok) {
    r->dump_path[0] = L'\0';
    r->dump_path_utf8[0] = '\0';
  }
}

static const char *dd_test_crash_exception_name(DWORD code) {
  switch (code) {
  case EXCEPTION_ACCESS_VIOLATION:
    return "access violation";
  case EXCEPTION_STACK_OVERFLOW:
    return "stack overflow";
  case EXCEPTION_INT_DIVIDE_BY_ZERO:
    return "integer divide by zero";
  case EXCEPTION_INT_OVERFLOW:
    return "integer overflow";
  case EXCEPTION_ILLEGAL_INSTRUCTION:
    return "illegal instruction";
  case EXCEPTION_PRIV_INSTRUCTION:
    return "privileged instruction";
  case EXCEPTION_IN_PAGE_ERROR:
    return "in-page error";
  case EXCEPTION_BREAKPOINT:
    return "breakpoint";
  case EXCEPTION_DATATYPE_MISALIGNMENT:
    return "misalignment";
  case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
    return "array bounds exceeded";
  case EXCEPTION_FLT_DIVIDE_BY_ZERO:
    return "float divide by zero";
  case EXCEPTION_FLT_INVALID_OPERATION:
    return "float invalid operation";
  case EXCEPTION_FLT_OVERFLOW:
    return "float overflow";
  case EXCEPTION_FLT_UNDERFLOW:
    return "float underflow";
  case EXCEPTION_FLT_STACK_CHECK:
    return "float stack check";
  case EXCEPTION_GUARD_PAGE:
    return "guard page";
  case EXCEPTION_INVALID_HANDLE:
    return "invalid handle";
  case EXCEPTION_NONCONTINUABLE_EXCEPTION:
    return "noncontinuable exception";
  case 0xC0000374u:
    return "heap corruption";
  case 0xC0000409u:
    return "stack buffer overrun";
  case 0xC0000417u:
    return "invalid parameter";
  case 0xC0000420u:
    return "assertion failure";
  case 0x40000015u:
    return "abort";
  case 0xE06D7363u:
    return "C++ exception";
  default:
    return "unknown";
  }
}

/* Sets a walk's first frame from the registers, and says what processor they
 * are of. */
static DWORD dd_test_crash_start_walk(const CONTEXT *context,
                                      STACKFRAME64 *frame) {
  memset(frame, 0, sizeof *frame);
  frame->AddrPC.Mode = AddrModeFlat;
  frame->AddrFrame.Mode = AddrModeFlat;
  frame->AddrStack.Mode = AddrModeFlat;
#if defined(_M_X64) || defined(_M_AMD64)
  frame->AddrPC.Offset = context->Rip;
  frame->AddrFrame.Offset = context->Rbp;
  frame->AddrStack.Offset = context->Rsp;
  return IMAGE_FILE_MACHINE_AMD64;
#elif defined(_M_ARM64)
  frame->AddrPC.Offset = context->Pc;
  frame->AddrFrame.Offset = context->Fp;
  frame->AddrStack.Offset = context->Sp;
  return IMAGE_FILE_MACHINE_ARM64;
#elif defined(_M_IX86)
  frame->AddrPC.Offset = context->Eip;
  frame->AddrFrame.Offset = context->Ebp;
  frame->AddrStack.Offset = context->Esp;
  return IMAGE_FILE_MACHINE_I386;
#else
#error "dd_test.h: no stack walk for this processor"
#endif
}

/* Takes dbghelp's lock. A crash's report waits for it at most five seconds, and
   not at all for the thread that crashed while it held it: false when it goes
   on without it. */
static bool dd_test_crash_lock_dbghelp(bool reporting) {
  dd_test_crash_state *r = &dd_test_reporter;
  const LONG self = (LONG)GetCurrentThreadId();
  const ULONGLONG start = GetTickCount64();
  for (;;) {
    const LONG holder = InterlockedCompareExchange(&r->dbghelp_owner, self, 0);
    if (holder == 0) {
      return true;
    }
    if (reporting && ((DWORD)holder == r->crashed_thread ||
                      GetTickCount64() - start > 5000)) {
      return false;
    }
    Sleep(1);
  }
}

static void dd_test_crash_unlock_dbghelp(void) {
  (void)InterlockedExchange(&dd_test_reporter.dbghelp_owner, 0);
}

/* Loads the modules' symbols at the first use, from beside the program and
   where each module says its PDB is - never a symbol server; refresh takes in
   the modules loaded since. Called with dbghelp's lock. */
static bool dd_test_crash_symbols(bool refresh) {
  dd_test_crash_state *r = &dd_test_reporter;
  if (!r->symbols_tried) {
    r->symbols_tried = true;
    if (r->process == NULL &&
        !DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(),
                         GetCurrentProcess(), &r->process, 0, FALSE,
                         DUPLICATE_SAME_ACCESS)) {
      r->process = NULL;
    }
    (void)SymSetOptions(SymGetOptions() | SYMOPT_DEFERRED_LOADS |
                        SYMOPT_FAIL_CRITICAL_ERRORS | SYMOPT_LOAD_LINES |
                        SYMOPT_NO_PROMPTS | SYMOPT_UNDNAME);
    r->symbols =
        r->process != NULL &&
        SymInitializeW(r->process, r->exe_dir[0] != L'\0' ? r->exe_dir : NULL,
                       TRUE) != FALSE;
  } else if (r->symbols && refresh) {
    (void)SymRefreshModuleList(r->process);
  }
  return r->symbols;
}

static bool dd_test_crash_is_ours(const wchar_t *name) {
  static const char prefix[] = "dd_test_crash_";
  size_t i;
  for (i = 0; prefix[i] != '\0'; ++i) {
    if (name[i] != (wchar_t)prefix[i]) {
      return false;
    }
  }
  return true;
}

/* Writes "  at ..." for the code at pc: its function, file and line; its
   function and module+offset; its module+offset; or its address. With
   skip_ours, writes nothing for the reporter's own functions and returns false.
   Called with dbghelp's lock. */
static bool dd_test_crash_name_frame(DWORD64 pc, bool skip_ours) {
  dd_test_crash_state *r = &dd_test_reporter;
  struct {
    SYMBOL_INFOW info;
    wchar_t more[256];
  } symbol;
  IMAGEHLP_LINEW64 line;
  IMAGEHLP_MODULEW64 module;
  DWORD64 symbol_offset = 0;
  DWORD line_offset = 0;
  bool named = false;
  bool lined = false;
  bool found = false;
  dd_test_crash_text text;
  memset(&symbol, 0, sizeof symbol);
  memset(&line, 0, sizeof line);
  memset(&module, 0, sizeof module);
  symbol.info.SizeOfStruct = sizeof symbol.info;
  symbol.info.MaxNameLen = 256;
  line.SizeOfStruct = sizeof line;
  module.SizeOfStruct = sizeof module;
  if (r->symbols) {
    named = SymFromAddrW(r->process, pc, &symbol_offset, &symbol.info) != FALSE;
    lined = named &&
            SymGetLineFromAddrW64(r->process, pc, &line_offset, &line) != FALSE;
    found = SymGetModuleInfoW64(r->process, pc, &module) != FALSE;
    /* dbghelp takes a PDB of the program's name even when the image has nothing
       to match it against - one left from an earlier link with /DEBUG - and its
       names are then wrong: such a module's frames are given by module+offset.
     */
    if (found && (module.PdbUnmatched || module.DbgUnmatched)) {
      named = false;
      lined = false;
    }
  }
  if (named && skip_ours && dd_test_crash_is_ours(symbol.info.Name)) {
    return false;
  }
  text.len = 0;
  dd_test_crash_add(&text, "  at ");
  if (named) {
    dd_test_crash_add_wide(&text, symbol.info.Name);
    dd_test_crash_add(&text, " (");
  }
  if (lined) {
    dd_test_crash_add_wide(&text, line.FileName);
    dd_test_crash_add(&text, ":");
    dd_test_crash_add_dec(&text, line.LineNumber);
  } else if (found) {
    const wchar_t *file = module.ImageName;
    const wchar_t *p;
    for (p = module.ImageName; *p != L'\0'; ++p) {
      if (*p == L'\\' || *p == L'/') {
        file = p + 1;
      }
    }
    dd_test_crash_add_wide(&text, file);
    dd_test_crash_add(&text, "+0x");
    dd_test_crash_add_hex(&text, pc - module.BaseOfImage, 1);
  } else {
    dd_test_crash_add(&text, "0x");
    dd_test_crash_add_hex(&text, pc, 16);
  }
  dd_test_crash_add(&text, named ? ")\n" : "\n");
  dd_test_crash_emit(&text);
  return true;
}

/* The crashed thread's frames, from the crash's registers; a frame past the
   first is named at its return address less one, the call's own place. Called
   with dbghelp's lock. */
static void dd_test_crash_walk(void) {
  dd_test_crash_state *r = &dd_test_reporter;
  STACKFRAME64 frame;
  DWORD machine;
  HANDLE thread;
  unsigned i;
  bool leading = !r->real;
  memcpy(&r->context, r->pointers->ContextRecord, sizeof r->context);
  machine = dd_test_crash_start_walk(&r->context, &frame);
  thread = OpenThread(THREAD_QUERY_INFORMATION | THREAD_GET_CONTEXT, FALSE,
                      r->crashed_thread);
  for (i = 0; i < 64; ++i) {
    DWORD64 pc;
    if (!StackWalk64(machine, r->process,
                     thread != NULL ? thread : GetCurrentThread(), &frame,
                     &r->context, NULL, SymFunctionTableAccess64,
                     SymGetModuleBase64, NULL) ||
        frame.AddrPC.Offset == 0) {
      break;
    }
    pc = frame.AddrPC.Offset;
    if (i != 0 || !r->real) {
      pc -= 1;
    }
    /* An abort's walk starts in the reporter, which only the frames after it
     * are news of. */
    if (dd_test_crash_name_frame(pc, leading)) {
      leading = false;
    }
  }
  if (thread != NULL) {
    (void)CloseHandle(thread);
  }
}

/* Writes the minidump - the crashed thread's registers and stack, and the
   memory they point at - and its path. Called with dbghelp's lock. */
static void dd_test_crash_dump(void) {
  dd_test_crash_state *r = &dd_test_reporter;
  MINIDUMP_EXCEPTION_INFORMATION info;
  dd_test_crash_text text;
  DWORD error = ERROR_PATH_NOT_FOUND;
  BOOL written = FALSE;
  if (r->dump_path[0] != L'\0' && r->process != NULL) {
    const HANDLE file = CreateFileW(r->dump_path, GENERIC_WRITE, 0, NULL,
                                    CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
      error = GetLastError();
    } else {
      info.ThreadId = r->crashed_thread;
      info.ExceptionPointers = r->pointers;
      info.ClientPointers = FALSE;
      written = MiniDumpWriteDump(
          r->process, GetCurrentProcessId(), file,
          (MINIDUMP_TYPE)(MiniDumpWithIndirectlyReferencedMemory |
                          MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules),
          &info, NULL, NULL);
      error = written ? 0 : GetLastError();
      (void)CloseHandle(file);
      if (!written) {
        (void)DeleteFileW(r->dump_path);
      }
    }
  }
  text.len = 0;
  if (written) {
    dd_test_crash_add(&text, "dump: ");
    dd_test_crash_add(&text, r->dump_path_utf8);
    dd_test_crash_add(&text, "\n");
  } else {
    dd_test_crash_add(&text, "dump: none (error 0x");
    dd_test_crash_add_hex(&text, error, 8);
    dd_test_crash_add(&text, ")\n");
  }
  dd_test_crash_emit(&text);
}

static void dd_test_crash_report(void) {
  dd_test_crash_state *r = &dd_test_reporter;
  const EXCEPTION_RECORD *record = r->pointers->ExceptionRecord;
  const char *name = r->names[r->name_index];
  dd_test_crash_text text;
  bool locked;
  text.len = 0;
  if (r->real) {
    dd_test_crash_add(&text, "fault: exception 0x");
    dd_test_crash_add_hex(&text, record->ExceptionCode, 8);
    dd_test_crash_add(&text, " (");
    dd_test_crash_add(&text,
                      dd_test_crash_exception_name(record->ExceptionCode));
    dd_test_crash_add(&text, ") at 0x");
    dd_test_crash_add_hex(&text, (uint64_t)(uintptr_t)record->ExceptionAddress,
                          16);
    dd_test_crash_add(&text, "\n");
    if ((record->ExceptionCode == EXCEPTION_ACCESS_VIOLATION ||
         record->ExceptionCode == EXCEPTION_IN_PAGE_ERROR) &&
        record->NumberParameters >= 2) {
      const ULONG_PTR kind = record->ExceptionInformation[0];
      dd_test_crash_add(&text, kind == 0   ? "access: read 0x"
                               : kind == 1 ? "access: write 0x"
                               : kind == 8 ? "access: execute 0x"
                                           : "access: 0x");
      dd_test_crash_add_hex(&text, (uint64_t)record->ExceptionInformation[1],
                            16);
      dd_test_crash_add(&text, "\n");
    }
  } else {
    dd_test_crash_add(&text, "fault: ");
    dd_test_crash_add(&text, r->what);
    dd_test_crash_add(&text, "\n");
  }
  dd_test_crash_add(&text, "case: ");
  dd_test_crash_add(&text, name[0] != '\0' ? name : "none");
  dd_test_crash_add(&text, "\n");
  dd_test_crash_emit(&text);
  /* The frames first: a dump can take a while, or fail. */
  locked = dd_test_crash_lock_dbghelp(true);
  (void)dd_test_crash_symbols(true);
  dd_test_crash_walk();
  dd_test_crash_dump();
  if (locked) {
    dd_test_crash_unlock_dbghelp();
  }
}

static DWORD WINAPI dd_test_crash_reporter(void *started) {
  /* Running: past the system's start of a thread, whose C runtime allocates -
   * which a crash in its heap holds. */
  (void)SetEvent((HANDLE)started);
  if (WaitForSingleObject(dd_test_reporter.wake, INFINITE) == WAIT_OBJECT_0) {
    dd_test_crash_report();
    (void)SetEvent(dd_test_reporter.done);
  }
  return 0;
}

/* Reports a crash, once, from the reporter thread, then ends the process with
   exit_code. A thread that crashes while another's is reported waits for the
   end; the crashing thread or the reporter crashing again says so and ends it.
 */
static void dd_test_crash_end(EXCEPTION_POINTERS *pointers, bool real,
                              const char *what, DWORD exit_code) {
  dd_test_crash_state *r = &dd_test_reporter;
  const DWORD self = GetCurrentThreadId();
  const LONG holder = InterlockedCompareExchange(&r->owner, (LONG)self, 0);
  if (IsDebuggerPresent()) {
    DebugBreak();
  }
  if (holder != 0) {
    if ((DWORD)holder == self || self == r->thread_id) {
      dd_test_crash_say("fault: another crash while reporting\n");
      (void)TerminateProcess(GetCurrentProcess(),
                             r->exit_code != 0 ? r->exit_code : exit_code);
    }
    for (;;) {
      Sleep(INFINITE);
    }
  }
  r->pointers = pointers;
  r->crashed_thread = self;
  r->real = real;
  r->exit_code = exit_code;
  dd_test_crash_copy(r->what, sizeof r->what, what);
  if (r->thread != NULL && SetEvent(r->wake) != FALSE) {
    if (WaitForSingleObject(r->done, 30000) != WAIT_OBJECT_0) {
      dd_test_crash_say("report: not finished in 30 s\n");
    }
  } else if (!real || pointers->ExceptionRecord->ExceptionCode !=
                          EXCEPTION_STACK_OVERFLOW) {
    dd_test_crash_report();
  } else {
    dd_test_crash_say("fault: exception 0xc00000fd (stack overflow)\n");
  }
  (void)TerminateProcess(GetCurrentProcess(), exit_code);
}

/* What the C runtime ends the process for is reported as an exception raised
   here, so the walk and the dump start where it was found. */
static void dd_test_crash_raise(const char *what, DWORD code) {
  CONTEXT context;
  EXCEPTION_RECORD record;
  EXCEPTION_POINTERS pointers;
  STACKFRAME64 frame;
  memset(&context, 0, sizeof context);
  memset(&record, 0, sizeof record);
  RtlCaptureContext(&context);
  (void)dd_test_crash_start_walk(&context, &frame);
  record.ExceptionCode = code;
  record.ExceptionFlags = EXCEPTION_NONCONTINUABLE;
  record.ExceptionAddress = (void *)(uintptr_t)frame.AddrPC.Offset;
  pointers.ExceptionRecord = &record;
  pointers.ContextRecord = &context;
  dd_test_crash_end(&pointers, false, what, 3);
}

static void __cdecl dd_test_crash_abort(int sig) {
  (void)sig;
  dd_test_crash_raise("abort", 0x40000015u);
}

static void __cdecl dd_test_crash_invalid_parameter(const wchar_t *expression,
                                                    const wchar_t *function,
                                                    const wchar_t *file,
                                                    unsigned int line,
                                                    uintptr_t reserved) {
  dd_test_crash_text what;
  (void)reserved;
  what.len = 0;
  dd_test_crash_add(&what, "invalid parameter");
  if (expression != NULL) {
    dd_test_crash_add(&what, ": ");
    dd_test_crash_add_wide(&what, expression);
  }
  if (function != NULL) {
    dd_test_crash_add(&what, " in ");
    dd_test_crash_add_wide(&what, function);
  }
  if (file != NULL) {
    dd_test_crash_add(&what, " (");
    dd_test_crash_add_wide(&what, file);
    dd_test_crash_add(&what, ":");
    dd_test_crash_add_dec(&what, line);
    dd_test_crash_add(&what, ")");
  }
  dd_test_crash_raise(what.p, 0xC0000417u);
}

#if defined(_DEBUG)
/* The C runtime's message spans lines, and a report's fault is one: its breaks
 * become spaces. */
static void dd_test_crash_one_line(dd_test_crash_text *text) {
  size_t out = 0;
  bool gap = false;
  for (size_t i = 0; i < text->len; ++i) {
    const char c = text->p[i];
    if (c == '\n' || c == '\r') {
      gap = out > 0;
      continue;
    }
    if (gap && text->p[out - 1] != ' ' && c != ' ') {
      text->p[out++] = ' ';
    }
    gap = false;
    text->p[out++] = c;
  }
  text->len = out;
  text->p[out] = '\0';
}

/* A failed check of the Debug C runtime: an assertion, a heap it found damaged.
 * Its warnings go on as they would. */
static int __cdecl dd_test_crash_crt_report(int type, char *message,
                                            int *result) {
  dd_test_crash_text what;
  if (type == _CRT_WARN) {
    return FALSE;
  }
  what.len = 0;
  dd_test_crash_add(&what,
                    type == _CRT_ASSERT ? "CRT assertion: " : "CRT error: ");
  dd_test_crash_add(&what, message);
  dd_test_crash_one_line(&what);
  if (result != NULL) {
    *result = 0;
  }
  dd_test_crash_raise(what.p, 0xC0000420u);
  return TRUE;
}

static int __cdecl dd_test_crash_crt_report_wide(int type, wchar_t *message,
                                                 int *result) {
  dd_test_crash_text what;
  if (type == _CRT_WARN) {
    return FALSE;
  }
  what.len = 0;
  dd_test_crash_add(&what,
                    type == _CRT_ASSERT ? "CRT assertion: " : "CRT error: ");
  if (message != NULL) {
    dd_test_crash_add_wide(&what, message);
  }
  dd_test_crash_one_line(&what);
  if (result != NULL) {
    *result = 0;
  }
  dd_test_crash_raise(what.p, 0xC0000420u);
  return TRUE;
}
#endif

#if !defined(__SANITIZE_ADDRESS__)
static LONG WINAPI dd_test_crash_unhandled(EXCEPTION_POINTERS *pointers) {
  dd_test_crash_end(pointers, true, NULL,
                    pointers->ExceptionRecord->ExceptionCode);
  return EXCEPTION_EXECUTE_HANDLER;
}

/* A stack overflow seldom leaves the stack the system's dispatch to the
   unhandled-exception filter takes, so it is taken here, first; but only while
   that filter is still the reporter's, so a program's own reporter gets its
   own. */
static LONG WINAPI dd_test_crash_overflow(EXCEPTION_POINTERS *pointers) {
  LPTOP_LEVEL_EXCEPTION_FILTER current;
  if (pointers->ExceptionRecord->ExceptionCode != EXCEPTION_STACK_OVERFLOW ||
      IsDebuggerPresent()) {
    return EXCEPTION_CONTINUE_SEARCH;
  }
  current = SetUnhandledExceptionFilter(dd_test_crash_unhandled);
  if (current != dd_test_crash_unhandled) {
    (void)SetUnhandledExceptionFilter(current);
    return EXCEPTION_CONTINUE_SEARCH;
  }
  return dd_test_crash_unhandled(pointers);
}
#endif

void dd_test_crash_install(const char *dir) {
  dd_test_crash_state *r = &dd_test_reporter;
  ULONG guarantee = 64 * 1024;
  dd_test_crash_name_dump(dir);
  if (r->installed) {
    return;
  }
  r->installed = true;
  /* Report on stderr and end, rather than wait at a dialog no one will answer.
   */
  (void)_set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
  (void)_set_error_mode(_OUT_TO_STDERR);
  (void)_CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
  (void)_CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
  (void)_CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
  (void)_CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
  (void)SetErrorMode(GetErrorMode() | SEM_FAILCRITICALERRORS |
                     SEM_NOGPFAULTERRORBOX);
  /* The room a stack overflow of the main thread leaves its handler. */
  (void)SetThreadStackGuarantee(&guarantee);
  if (!DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(),
                       GetCurrentProcess(), &r->process, 0, FALSE,
                       DUPLICATE_SAME_ACCESS)) {
    r->process = NULL;
  }
  r->wake = CreateEventW(NULL, TRUE, FALSE, NULL);
  r->done = CreateEventW(NULL, TRUE, FALSE, NULL);
  if (r->wake != NULL && r->done != NULL) {
    const HANDLE started = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (started != NULL) {
      r->thread =
          CreateThread(NULL, 1024 * 1024, dd_test_crash_reporter, started,
                       STACK_SIZE_PARAM_IS_A_RESERVATION, &r->thread_id);
      if (r->thread == NULL ||
          WaitForSingleObject(started, 10000) == WAIT_OBJECT_0) {
        (void)CloseHandle(started);
      } else {
        /* A crash the reporter could not start for would wait for it in vain:
           report on the crashing thread. Its event stays open for it, should it
           start after all. */
        (void)CloseHandle(r->thread);
        r->thread = NULL;
        r->thread_id = 0;
      }
    }
  }
  (void)signal(SIGABRT, dd_test_crash_abort);
  (void)_set_invalid_parameter_handler(dd_test_crash_invalid_parameter);
#if defined(_DEBUG)
  (void)_CrtSetReportHook2(_CRT_RPTHOOK_INSTALL, dd_test_crash_crt_report);
  (void)_CrtSetReportHookW2(_CRT_RPTHOOK_INSTALL,
                            dd_test_crash_crt_report_wide);
#endif
  /* AddressSanitizer reports a fault itself, and better. */
#if !defined(__SANITIZE_ADDRESS__)
  (void)SetUnhandledExceptionFilter(dd_test_crash_unhandled);
  (void)AddVectoredExceptionHandler(1, dd_test_crash_overflow);
#endif
}

void dd_test_crash_case(const char *name) {
  dd_test_crash_state *r = &dd_test_reporter;
  const LONG next = r->name_index == 0 ? 1 : 0;
  dd_test_crash_copy(r->names[next], sizeof r->names[next], name);
  (void)InterlockedExchange(&r->name_index, next);
}

void dd_test_crash_print_frame(const void *pc) {
  dd_test_crash_state *r = &dd_test_reporter;
  const DWORD64 address = (DWORD64)(uintptr_t)pc;
  const bool locked = dd_test_crash_lock_dbghelp(false);
  (void)fflush(stderr);
  if (dd_test_crash_symbols(false) &&
      SymGetModuleBase64(r->process, address) == 0) {
    (void)SymRefreshModuleList(r->process);
  }
  (void)dd_test_crash_name_frame(address != 0 ? address - 1 : 0, false);
  if (locked) {
    dd_test_crash_unlock_dbghelp();
  }
}

#else

#include <signal.h>
#include <stdatomic.h>
#include <unistd.h>
#if defined(__GLIBC__) || defined(__APPLE__)
#include <execinfo.h>
#endif

typedef struct dd_test_crash_state {
  char names[2][512]; /* the case running: the next is written to the one not
                         current, then published */
  atomic_int name_index;
  bool installed;
#if defined(SA_ONSTACK)
  char altstack[64 * 1024]; /* the main thread's room to report its stack
                               overflowing */
#endif
} dd_test_crash_state;

static dd_test_crash_state dd_test_reporter;
static atomic_flag dd_test_crash_busy = ATOMIC_FLAG_INIT;

/* The signals a crash raises. A sanitizer reports all but an abort itself, and
 * better. */
static const int dd_test_crash_signals[] = {
    SIGABRT, SIGSEGV, SIGFPE, SIGILL,
#if defined(SIGBUS)
    SIGBUS,
#endif
};

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
static const bool dd_test_crash_sanitized = true;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) ||     \
    __has_feature(memory_sanitizer)
static const bool dd_test_crash_sanitized = true;
#else
static const bool dd_test_crash_sanitized = false;
#endif
#else
static const bool dd_test_crash_sanitized = false;
#endif

static void dd_test_crash_say(const char *s) {
  size_t left = strlen(s);
  while (left > 0) {
    const ssize_t wrote = write(STDERR_FILENO, s, left);
    if (wrote <= 0) {
      return;
    }
    s += wrote;
    left -= (size_t)wrote;
  }
}

static const char *dd_test_crash_signal_name(int sig) {
  if (sig == SIGSEGV) {
    return "SIGSEGV";
  }
#if defined(SIGBUS)
  if (sig == SIGBUS) {
    return "SIGBUS";
  }
#endif
  if (sig == SIGFPE) {
    return "SIGFPE";
  }
  if (sig == SIGILL) {
    return "SIGILL";
  }
  return sig == SIGABRT ? "SIGABRT" : "signal";
}

/* Says what, where and in which case, then raises the signal again with the
   system's own handling, which ends the process as the crash would have. Only
   calls a signal handler may make, but backtrace, loaded at install. */
#if defined(SA_SIGINFO)
static void dd_test_crash_signal(int sig, siginfo_t *info, void *context)
#else
static void dd_test_crash_signal(int sig)
#endif
{
  const char *name =
      dd_test_reporter.names[atomic_load(&dd_test_reporter.name_index)];
  dd_test_crash_text text;
  size_t i;
  if (atomic_flag_test_and_set(&dd_test_crash_busy)) {
    for (;;) {
      (void)pause();
    }
  }
  for (i = 0;
       i < sizeof dd_test_crash_signals / sizeof dd_test_crash_signals[0];
       ++i) {
    (void)signal(dd_test_crash_signals[i], SIG_DFL);
  }
  text.len = 0;
  dd_test_crash_add(&text, "fault: signal ");
  dd_test_crash_add_dec(&text, (uint64_t)sig);
  dd_test_crash_add(&text, " (");
  dd_test_crash_add(&text, dd_test_crash_signal_name(sig));
  dd_test_crash_add(&text, ")\n");
#if defined(SA_SIGINFO)
  (void)context;
  if (info != NULL && sig != SIGABRT && sig != SIGFPE && sig != SIGILL) {
    dd_test_crash_add(&text, "access: 0x");
    dd_test_crash_add_hex(&text, (uint64_t)(uintptr_t)info->si_addr, 16);
    dd_test_crash_add(&text, "\n");
  }
#endif
  dd_test_crash_add(&text, "case: ");
  dd_test_crash_add(&text, name[0] != '\0' ? name : "none");
  dd_test_crash_add(&text, "\n");
  dd_test_crash_emit(&text);
#if defined(__GLIBC__) || defined(__APPLE__)
  {
    /* The first frame is this handler's. */
    void *frames[64];
    const int count = backtrace(frames, 64);
    int f;
    for (f = 1; f < count; ++f) {
      dd_test_crash_say("  at ");
      backtrace_symbols_fd(&frames[f], 1, STDERR_FILENO);
    }
  }
#endif
  (void)raise(sig);
}

void dd_test_crash_install(const char *dir) {
  size_t i;
  (void)dir;
  if (dd_test_reporter.installed) {
    return;
  }
  dd_test_reporter.installed = true;
#if defined(__GLIBC__) || defined(__APPLE__)
  {
    /* backtrace loads what it unwinds with at its first call, which a signal
     * handler may not. */
    void *warm[2];
    (void)backtrace(warm, 2);
  }
#endif
#if defined(SA_SIGINFO)
  {
    struct sigaction action;
    memset(&action, 0, sizeof action);
    (void)sigemptyset(&action.sa_mask);
    action.sa_sigaction = dd_test_crash_signal;
    action.sa_flags = SA_SIGINFO;
#if defined(SA_ONSTACK)
    if (!dd_test_crash_sanitized) {
      stack_t alt;
      memset(&alt, 0, sizeof alt);
      alt.ss_sp = dd_test_reporter.altstack;
      alt.ss_size = sizeof dd_test_reporter.altstack;
      if (sigaltstack(&alt, NULL) == 0) {
        action.sa_flags |= SA_ONSTACK;
      }
    }
#endif
    for (i = 0;
         i < sizeof dd_test_crash_signals / sizeof dd_test_crash_signals[0];
         ++i) {
      if (dd_test_crash_signals[i] == SIGABRT || !dd_test_crash_sanitized) {
        (void)sigaction(dd_test_crash_signals[i], &action, NULL);
      }
    }
  }
#else
  /* Compiled without POSIX's declarations (strict C17 on glibc): ISO C's
   * signal, without the fault's address. */
  for (i = 0;
       i < sizeof dd_test_crash_signals / sizeof dd_test_crash_signals[0];
       ++i) {
    if (dd_test_crash_signals[i] == SIGABRT || !dd_test_crash_sanitized) {
      (void)signal(dd_test_crash_signals[i], dd_test_crash_signal);
    }
  }
#endif
}

void dd_test_crash_case(const char *name) {
  const int next = atomic_load(&dd_test_reporter.name_index) == 0 ? 1 : 0;
  dd_test_crash_copy(dd_test_reporter.names[next],
                     sizeof dd_test_reporter.names[next], name);
  atomic_store(&dd_test_reporter.name_index, next);
}

void dd_test_crash_print_frame(const void *pc) {
  (void)fflush(stderr);
#if defined(__GLIBC__) || defined(__APPLE__)
  {
    void *frame = (void *)(uintptr_t)pc;
    dd_test_crash_say("  at ");
    backtrace_symbols_fd(&frame, 1, STDERR_FILENO);
  }
#else
  {
    dd_test_crash_text text;
    text.len = 0;
    dd_test_crash_add(&text, "  at 0x");
    dd_test_crash_add_hex(&text, (uint64_t)(uintptr_t)pc, 16);
    dd_test_crash_add(&text, "\n");
    dd_test_crash_emit(&text);
  }
#endif
}

#endif

#endif
