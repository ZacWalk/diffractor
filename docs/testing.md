# Testing

Diffractor's checks, its test program, and where each test belongs. The rules every repository shares are dd's
[testing](../../dd/docs/testing.md): the tally each test runs on, what a test may touch, how an application is tested,
and how a test proves it can fail. This document holds what is Diffractor's own: the checks CTest runs and the presets
that run them, the test program and its options, the taxonomy, the parity sweeps, the fixtures, testing without a
window, and the checks run by hand. What a change must pass before it is done is dd's
[checking a change](../../dd/docs/build.md#checking-a-change).

## The suite

`dd test` builds, then runs CTest over the checks registered at the end of `CMakeLists.txt`. Each is named
`diffractor.<check>` and runs from the source root. Each is labelled `diffractor` and `headless`, since none shows a
window, and `dd-h`, `alloc-sites`, `unit` and `validate-po` are labelled `unit` as well. Diffractor builds on Windows
and Linux; "both" below means both of them.

| Check | Platform | Timeout | What it checks |
| --- | --- | --- | --- |
| `dd-h` | both | 60 s | `include/dd.h` and `tests/dd_test.h` are the sibling `dd` checkout's |
| `alloc-sites` | both | 60 s | no C file in `src`, `include` or `tests` allocates outside the base |
| `agent` | both | 300 s | libdesktop's agent test, on a profile and a collection in the build tree |
| `unit` | both | 900 s | the test program, every test: 2400 s in Debug, 7200 s sanitized |
| `agent-session` | both | 300 s | `tools/test_mcp_session.py`, an agent session driven end to end: 900 s on Linux |
| `validate-po` | Windows | 120 s | `diffractor /validate-po`: the application checks its translation catalogs |
| `lint` | Windows | 300 s | `tools/lint_repo.ps1`, the repository's lint |
| `release-tools` | Windows | 120 s | `tools/test_release_tools.ps1`: finding SymStore, and publishing symbols |
| `headless-cli` | Windows | 120 s | `tools/test_headless_cli.ps1`: `dd.ps1`, and every verb of `tools/diffractor.ps1` |
| `translation-checker` | Windows | 120 s | `tools/test_check_translations.py`, the translation check's proof |
| `build-backend` | Windows | 120 s | `tools/test_dd_headless.py`: what `tools/dd.py test` runs |
| `windows7-imports` | Windows | 120 s | `tools/test_check_windows7_imports.py`, the import check's own proof |
| `cfg-targets` | Windows x64 Release | 120 s | `tools/check_cfg_targets.py`: the Control Flow Guard table lists every function whose address the program stores and every place `longjmp` returns to. A call or jump to one it omits ends the program |
| `translations` | Windows | 120 s | `tools/check_translations.py`: checks English text and plural keys against the `.po` catalogs. Keys absent from every catalog fail; `--strict` also fails on individual gaps. Use `--usage` to review production references by key in `tmp/translation_report.md`; computed lookups need manual review. |

A check whose tools are missing is not registered, and CMake warns: without `pwsh`, the three PowerShell checks;
without Python 3, the five Python checks and `agent-session`. The `agent` check needs Python 3.9, or CMake reports that
there is no agent test. On Linux, `unit` runs with SDL's offscreen driver, and `agent-session` needs `xvfb-run`,
`xauth` and Python 3: it runs under an X server of its own, so that even a native popup stays out of sight. A sanitized
Linux build reads `tools/lsan-linux.supp`, which suppresses fontconfig's leaks.

`dd-h` compares the vendored headers with those of the `dd` checkout beside this one, ignoring line endings; with no
checkout there, it checks only that each copy is present and carries its guard. `alloc-sites` allows the C runtime's
allocator in the base (`src/df_base.c`) and `tests/dd_test.h` alone, and in two files that give back what a library
allocated with it: libmtp's strings (`src/platform_linux_mtp_libmtp.c`) and the buffer libjpeg's `jpeg_mem_dest` grows
(`tests/test_files.c`).

`agent-session` drives an `-mcp` session over its pipes, as an MCP client does ([mcp.md](mcp.md)): the handshake, the
tools and what the session withholds; a Movie project checked without a window, and the window made out of sight by the
first tool that needs one; search, the controls, a menu opened, read and cancelled, a screenshot and the paint
diagnostics; the task panels filled in and reviewed; Locate proposing a place from the photo taken nearest in time; an
argument refused; and the end of input ending the session. A second session, allowed to write, types a search into the
address box, waits while a large photo is decoded, reads Convert's output back, imports a folder twice, taking nothing
the second time, and on Windows meets the prompt Windows shows when Delete finds a file held open. Face sessions run on
libfacedetection's sample photographs, and an import in a French profile on the French catalog; each is skipped,
saying so, where what it needs is missing, as is the second screen's check on a machine with one screen.

### Presets and commands

| Command | Windows (`dd.ps1`) | Linux (`./dd`) |
| --- | --- | --- |
| `test` | `debug-checks`, then `release` | `linux-debug`, then `linux-release` |
| `test-debug` | `debug-checks` | `linux-debug` |
| `test-release` | `release` | `linux-release` |
| `asan` | `asan` | `linux-asan` |

Each command builds its configuration first, and passes what follows it to `ctest`: `.\dd.ps1 test-release -R agent`
runs the two agent checks, and `-L unit` the four labelled `unit`. Every test preset prints a failed check's output and
fails when it selects no check.

**For unattended tests on a live desktop, use strict isolation.** `.\dd.ps1 test-debug -R
'^diffractor\.(dd-h|alloc-sites|lint)$'` selects checks that do not start Diffractor. For a unit case, use
`-test-isolated:` as described below. The `headless` label and a private profile do not isolate native clipboard
or system settings, so run the normal suite and agent sessions only in an environment that does.

**The Debug gate leaves out the suite on Windows.** The suite takes a quarter of an hour in Debug, so `debug-checks`
excludes `diffractor.unit`, and `dd test` runs the suite once, in Release. `ctest --preset debug` runs it in Debug.
Linux's `linux-debug` has no such filter, so `./dd test-debug` runs it, and the sanitizer presets run it everywhere.

The two [long ASan runs](#the-long-asan-runs), `asan-read` and `asan-write`, are commands of their own.

The macOS presets exist, but a macOS configure stops: Diffractor builds on Windows and Linux. `tools/dd.py test`
([linux.md](linux.md)) runs the `diffractor.*` checks in its own build tree; given arguments, it runs the test program
instead, with `/test` (`--test` outside Windows) before them. Its `--label` takes only a pattern that matches
`headless`, which every check carries.

### Checks run by hand

| Check | What it proves |
| --- | --- |
| `pwsh -File tools/lint_repo_selftest.ps1` | each lint rule can fail: it breaks a file, then restores it |
| `python tools/sweep_mcp.py <program>` | exercisable MCP controls and menus respond without fault ([the sweep](#the-sweep)) |
| `python tools/check_windows7_imports.py <program>` | the [Windows 7 import check](#the-windows-7-import-check) |
| `python tools/test_generate_icon.py` | the logo's translation, and the Store, desktop and installer artwork |
| `python tools/test_installer_close.py` | Windows with NSIS: setup waits for old and current copies, respects a refused close and stops on locked executables, using private hidden windows |
| `python tools/check_settings_usage.py` | which members of `df_settings` may be unused, read lexically |
| `tools/scan_unsafe_memory.py`, `tools/find_dead_and_duplicate_code.py` | lexical scans: unsafe memory, dead code |
| `tools/compare_ffmpeg_config.py` | Windows' and Linux's FFmpeg configurations, compared |

The lint's proof edits the repository's files, `docs/testing.md` among them, and restores each byte for byte. Static
analysis is dd's ([analysis](../../dd/docs/build.md#analysis)): `.csa.psd1` names `src`, less `src/app_icons.h`, in
`tools/dd.py`'s build tree.

## The test program

The tests are a program of their own, built from the application's code (the object library `diffractor_code`) and the
test sources, which `CMakeLists.txt` lists by name. It reads the fixtures and catalogs from beside itself, as the
application does, and is never packaged.

| Build | Windows, in `exe/` | Linux, in the build directory |
| --- | --- | --- |
| Release | `diffractor64-tests.exe` | `diffractor-tests` |
| Debug | `diffractor64-tests-d.exe` | `diffractor-tests` |
| Sanitized Debug | `diffractor64-tests-asan-d.exe` | `diffractor-tests` |

On Windows the stem follows the architecture - `diffractor32`, `diffractor-arm64` - and is `diffractor` in a Store
build. On Linux the build links `exe/test`, `exe/test-formats`, `exe/test-generated`, `exe/languages` and the location
lists beside the program rather than copying them: `exe/test` alone is around 100 MB.

**On Windows it is not a console program**, as the application is not, so PowerShell waits for it only when its output
is piped: run `exe\diffractor64-tests-d.exe /test:*layout* | Out-Host`, then read `$LASTEXITCODE`.

The test executable starts with a fresh temporary data folder for its log and settings, and removes it after shutdown.
Unless `/test-temp:` names another base, it also keeps its test fixtures there. To run a case without starting the
desktop platform at all, pass `"-test-isolated:Should parse command line"` as the only argument. This accepts
exact names from the audited allowlist in `tests/test_runner.c`. It does not start any clipboard or settings service.
`Should time visualizer to MP3 playback` decodes `test/Colorblind.mp3` and steps a simulated 120 Hz display
against the playback sample count, without opening an audio device.
`Should validate frame view definitions on first show` mounts the application's detached frame blocks on a
synthetic window, exercising the same definition checks as first show without running the views' callbacks.
The isolated search-index cases use synthetic folders and snapshots instead of building an index with the live
date-format settings. They check a recreated folder against a retained snapshot and a full scan when the evaluator's
folder list cannot be allocated.

Pass `"-test-tracker-fixture:C:\path\to\song.mod"` as the only argument to run the requested tracker case before
desktop startup. It reads that one module in place, checks native PCM and pattern seeks, then opens it through Items
with in-memory settings and pumps the player's commands and audio decoding without an audio device or saved history.

Given an agent's switch (`-mcp`, `-tool:`) and not `/test`, the test program serves the session as the application
does, with a fault's stack on stderr ([mcp.md](mcp.md)); otherwise it runs its tests. The application refuses `/test`,
saying that the tests are a program of their own, and exits 2.

### Options

| Option | What it does |
| --- | --- |
| none, or `/test` | runs every test |
| `/test:<filter>` | runs the tests the [filter](#filters) names; the last one given wins |
| `/test-temp:<folder>` | puts test fixtures in `<folder>`, made if missing, rather than in the private data folder |
| `-mcp`, `-tool:` | serves an agent's session instead, unless `/test` is given too ([mcp.md](mcp.md)) |
| `/profile:<folder>`, `/collection:<folder>` | a session's profile and collection; a profile not formed exits 2 |

A switch begins with `-`, `--` or, on Windows, `/`, and its name is matched without regard to case; a switch the
program does not know is ignored. Outside Windows `/` begins a path, so write `--test:`, and quote the filter from the
shell: `--test:'*layout*'`. A filter holding spaces is one argument: `"/test:Should parse search"`.

`/test-temp:` puts test fixtures on the file system it names: run the suite with it on a network share, a
mapped drive or a synced folder, and the same tests hold the write path there ([file-io.md](file-io.md)).

### Filters

The filter is one pattern, matched without regard to case against each test's name and against `<suite>.<name>`, the
suite being the test file's name without `test_` and `.c`: `search`, `app_2`, `platform_win`. `*` matches any run of
characters and `?` any one, and the pattern must match the whole name.

| Filter | Runs |
| --- | --- |
| `/test:*layout*` | every test whose name holds "layout" |
| `/test:search.*` | every test in `test_search.c` |
| `"/test:Should parse search"` | that test alone, and not "Should parse search input" |
| `/test:*movie*` | every test whose name holds "movie" |

**A filter that matches nothing fails**: the run prints `FAIL  no test matched the filter '<filter>'` and exits 1, so a
mistyped filter cannot pass by running nothing.

### Output and exit codes

```text
Running 3 tests...

  RUN   <name>
  PASS  <name> (12ms)
  RUN   <name>
  FAIL  <name> (40ms)
        <file>:<line>: <the first check that failed>
  RUN   <name>
  SKIP  <name> (0ms)
        <why it cannot run here>

========================================
Results: 1 passed, 1 failed, 2 total (1 skipped)
========================================
```

Each test is named as it starts, so a run that a crash ends names the test it was in. A test prints its time rather than
its count of checks, and a failure or a skip prints its message under it: a failure names its first failed check alone.
The total counts what passed and failed, not what skipped. A path in the run's folder that cannot be removed prints
`FAIL  temporary fixture cleanup` and counts as a failure.

| Code | When |
| --- | --- |
| 0 | every test selected passed or skipped, and the run removed its folder |
| 1 | a test failed, the filter matched nothing, two tests selected share a name, or a path could not be removed |
| 2 | the profile folder named with `/profile:` cannot be formed |
| 3 | an abort, or on Windows a failed check of the C runtime, after its report |
| other | a fault, after its report: on Windows the exception's code, `0xc0000005` for an access violation; on Linux the signal's, 139 in a shell |

No failure waits at a dialog. A fault or an abort prints a report on stderr, in a test run and in an agent's session
alike: what happened, the test it happened in, and the stack, named on Windows from the PDB, where a minidump is also
written beside the program as `<program>-crash-<pid>.dmp` ([dd's testing.md](../../dd/docs/testing.md#crashes)).

### Environment

| Variable | Read by | What it does |
| --- | --- | --- |
| `DF_TEST_LEAKS` | the runner | prints the allocations each leaking test left, with their stacks |
| `DIFFRACTOR_SCAN_PARITY_CORPUS` | `test_files_2.c` | folders, separated by `;`, read beyond the record |
| `DIFFRACTOR_SWEEP_DUMP` | `test_files_2.c` | a file: a line per outcome, its label and CRC-32C |
| `DIFFRACTOR_SWEEP_DUMP_TEXT` | `test_files_2.c` | with the dump, each outcome's bytes under its line |
| `DIFFRACTOR_SWEEP_DUMP_FULL` | `test_files_2.c` | with the dump, JPEG's and PNG's outcomes whole, not their shapes |
| `DIFFRACTOR_EXIF_RECORD` | `test_files_2.c` | a file: the EXIF read sweep's record |
| `DIFFRACTOR_XMP_CORPUS` | `test_metadata.c` | folders, separated by `;`, the XMP sweeps read too |
| `DIFFRACTOR_PROPERTY_RECORD` | `test_metadata.c` | a file: the property sweep's record |

Seven of the [parity sweeps](#the-parity-sweeps) read the extra folders, and ten dump, all but the PSD and EXIF-writing
sweeps adding the bytes. Each writes the dump whole, so dump one sweep at a time; two runs' dumps, compared, show which
outcome changed.

With `DF_TEST_LEAKS` set, a tracer in front of each test's tally keeps every live allocation's stack, and a test that
leaks prints to stderr, for each of up to eight distinct stacks, `leak: N allocation(s), B bytes, allocated` and up to
twelve frames, each as a crash report prints it ([dd's testing.md](../../dd/docs/testing.md#crashes)).

## Taxonomy

Each test file owns a subject, and its tests are one suite, named for the file ([filters](#filters)). The suites run
in this table's order, the platform's last. A subject too large for one file continues in numbered files, each with a
row of its own. The lint's `test-taxonomy` rule fails a `tests/test_*.c` file that this table does not name, and the
lint's proof renames the `test_search.c` row to watch the rule fail.

| File | Owns |
| --- | --- |
| `test_util.c` | strings, wildcards, versions, natural order, interning, cancelling, hashes, JSON, mapped files |
| `test_text.c` | dates in other languages, plural forms, the `.po` catalogs, platform messages, spelling |
| `test_render.c` | rasterising, YUV, the HDR cube, decode budgets, fades, charts, adjustments, the globe, panoramas |
| `test_files.c` | detecting formats, decoding and encoding, listing containers, `.nfo` files, the write path |
| `test_files_2.c` | the [parity sweeps](#the-parity-sweeps), codecs' metadata, Commodore media, raws, animation |
| `test_metadata.c` | EXIF, IPTC, XMP and ICC; editing tags, sidecars, presentation blocks, tokens in file names |
| `test_media_edit.c` | metadata writes, shell interop, bulk changes and undo, the write gate, edits, JPEG to JXL |
| `test_faces.c` | face regions, the handoff to libmug, the face record and store, the face book |
| `test_faces_2.c` | finding people, the order Unknown is reviewed in, naming, the Faces view |
| `test_av.c` | resuming, audio output, visualizers, probing, seeking, playback, hardware decode, HDR, hover preview |
| `test_av_2.c` | decoding, tracker and SID tunes, C64 emulation, subtitles, lossless remuxing and editing |
| `test_index.c` | the cache's schema, cached properties, roots and exclusions, thumbnails, duplicates, presence |
| `test_index_2.c` | the search index, thumbnails kept and trimmed, stale results, retries, sidecars, cloud files |
| `test_search.c` | parsing, matching terms and dates, selectors, selecting files, related results, prediction |
| `test_locations.c` | the gazetteer, naming places, distance, map queries, visits, the timeline, Places' groups |
| `test_movie.c` | geometry, crossfades and duration, captions and loudness, timeline edits and undo, `.dfv` files |
| `test_view.c` | the zoom model, the panorama's camera, the selector and scroller, gestures, Edit's drafts, Movie |
| `test_view_2.c` | views, controls, layout, documents, the search notice, the selector, review, dialogs |
| `test_view_3.c` | item geometry, sorting and grouping, tags, each kind of media shown, another screen, Explore |
| `test_app.c` | commands, bars, input, settings and Options, Movie batches, planning imports, renames, converts |
| `test_app_2.c` | sessions, collections, crash reports, duplicates, the sidebar, tooltips, context menus, Tab order |
| `test_app_3.c` | keyboard routing, the address box and completions, favourites, Movie renders, recording, tutorials |
| `test_platform_win.c` | Windows: the manifest, the D3D11VA device, a copied image, the Recycle Bin's wording |
| `test_platform_linux.c` | Linux: the Trash's wording, drives, symbols, file operations, the movie writer, recording |
| `test_platform_linux_mtp.c` | Linux: portable devices over a fake device, and libmtp with no device |
| `test_main.c` | no tests: the program's entry |
| `test_runner.c` | no tests: the runner |
| `test_runner_win.c`, `test_runner_linux.c` | no tests: each platform's suites, stacks and directory links |
| `test_fixtures.c` | no tests: the [fixtures](#fixtures) |
| `test_leaks.c` | no tests: the `DF_TEST_LEAKS` tracer |

Four headers serve them all. `test.h` holds the typed checks over `dd_test.h`'s - `df_expect_i32_eq`,
`df_expect_text_ieq`, `df_expect_image_eq` and their kin - each keeping the first failure's message. `test_fixtures.h`
declares the [fixtures](#fixtures), and `test_runner.h` each file's suite. `dd_test.h` is dd's, vendored, and the
`dd-h` check holds it to the `dd` checkout's.

### Placing a test

- **By subject.** A test goes in the file whose row names what it tests.
- **A name is a sentence.** It begins "Should" and says what should happen: "Should keep shared Import sidecars after
  Auto-rename". No two names are the same without regard to case: the runner fails a run that selects both.
- **An issue is named.** A test written for a reported fault names the issue in a comment above it,
  `// Issue #265 - <what went wrong>`, or in its name: "Issue #276: Should say copies are still being found until a
  pass is made".
- **A new file goes in three lists**: `DIFFRACTOR_TEST_SOURCES` in `CMakeLists.txt`, or
  `DIFFRACTOR_TEST_PLATFORM_SOURCES` for one platform's; its suite's declaration in `test_runner.h`, and its place in
  `portable_suites` in `test_runner.c` or in `df_test_platform_suites` in `test_runner_win.c` or `test_runner_linux.c`;
  and a row in this table.
- **A test is seen to fail before it passes**, as dd's
  [a test that can fail](../../dd/docs/testing.md#a-test-that-can-fail) asks.

## What the runner enforces

dd's [runner](../../dd/docs/testing.md#the-runner) and [allocation](../../dd/docs/testing.md#allocation) rules hold.
Diffractor's runner, `df_test_run` in `tests/test_runner.c`, adds these.

- **The tally is the application's allocator.** `df_alloc_use` makes each test's tally what `df_alloc` answers on
  every thread, behind a lock, so what a worker allocates while the test runs counts against the test. What lives as
  long as the process - the interned strings, the process-wide caches - comes from `df_alloc_process` and never counts,
  and the gazetteer and the shared index are made once a run, outside any tally ([fixtures](#fixtures)). A test that
  failed a check is reported by that check alone, not by its tally too.
- **Each test starts deferred.** The runner sets `DF_ASYNC_DEFERRED` before the first test and after each, which
  clears every refusal and makes the runner's thread the UI thread ([async modes](#async-modes)).
- **The tally is read before the drain.** After a test returns the runner checks its tally, then runs up to 1024 tasks
  still waiting, outside any tally. A block a waiting task holds counts as the test's leak, so a test drains what it
  posts.
- **Lent items are withdrawn.** Items a test lends as live (`df_items_set_live_for_test`,
  `df_items_set_live_set_for_test`) are withdrawn when it returns, so no later completion reaches its frame.
- **Names are unique.** Two selected tests whose names are the same without regard to case print
  `FAIL  duplicate test name '<name>'`; the run goes on, and exits 1.
- **The run cleans up.** After the last test the runner puts back the mode it found, frees the shared index and the
  gazetteer, and removes its folder; a path it cannot remove fails the run ([output](#output-and-exit-codes)).
- **Leaks can be traced.** With `DF_TEST_LEAKS` set, a tracer stands in front of each tally
  ([environment](#environment)).

## What a test must not do

dd's [what a test may touch](../../dd/docs/testing.md#what-a-test-may-touch) holds, and in Diffractor:

- **Change no fixture.** Tests read the fixture folders in place. A test that writes, renames or deletes copies what it
  needs into the run's folder first, at a path from `df_test_temps_next_path` or `df_test_temps_next_folder`.
- **Add nothing to `exe/test`.** Indexed, it holds 49 items, which `df_build_index` asserts and the search tests count,
  and the [parity sweeps](#the-parity-sweeps) read every file below it and `exe/test-formats`, asserting their counts
  and checksums. A fixture a test loads by path goes in `exe/test/excluded1`, which indexing skips; the sweeps still
  read it, so a file there of a format they decode changes their counts and checksums, and the same change updates
  them.
- **Share nothing else.** Beyond the gazetteer and the index over `exe/test` that `df_test_shared_context_get` makes
  once a run, a test makes its own state: an index, a view state, a player.
- **Keep no photograph of a person.** The face tests and sessions read libfacedetection's sample photographs from its
  fetched source, so this repository holds none.

## The parity sweeps

Thirteen tests in `test_files_2.c` hold a reader or a writer to a record. Each runs over a fixed set of inputs, folds
every outcome into a CRC-32C, and asserts the count of outcomes and the checksum as constants: a change that alters
one outcome fails the sweep, and a [dump](#environment) taken before and after shows which. The name says whose
outcomes the record holds: "Should decode PNGs as load_png did". "The fixtures" below are every file below `exe/test`
and `exe/test-formats`.

| Sweep | What it reads | Cut, corrupted |
| --- | --- | --- |
| Should decode PSDs as load_psd did | `exe/test`, and 29 PSDs it makes: 14 modes, raw and RLE, one over budget | yes |
| Should decode JPEGs as jpeg_decoder_x did | the fixtures | yes |
| Should read EXIF as Diffractor's parser did | the fixtures | yes |
| Should write EXIF as libexif did | 6001 sets of metadata, made from a fixed seed | no |
| Should list EXIF as libexif did | the fixtures' EXIF blocks | yes |
| Should list Commodore media as recorded | the fixtures, and programs, disks, tapes and cartridges it makes | yes |
| Should decode PNGs as load_png did | the fixtures, and 24 bytes of each IDAT corrupted, its CRC put right | yes |
| Should decode WebPs as load_webp did | the fixtures, and stills, animations and bare headers it makes | yes |
| Should decode HEIFs as load_heif did | the fixtures, and files it makes | yes |
| Should decode JXLs as load_jxl did | the fixtures, and `exe/test-generated`, its pixel rows hashed exactly | yes |
| Should load raws as load_raw did | the fixtures' two raws | yes |
| Should scan raws as scan_raw did | the fixtures' two raws | yes |
| Should encode as Diffractor's encoders did | surfaces it makes, in orientations 0-8, with 25 kinds of metadata | no |

A sweep that cuts and corrupts reads each input cut short at many lengths (`scan_parity_cut_points`), and with single
bytes corrupted (`scan_parity_corruption_position`). What a sweep makes, it makes the same way every run.

**The record holds on every platform, but where pixels differ.** The JPEG sweep checks every outcome's shape
everywhere, and the pixels of incomplete files on x64 alone, since x86 and ARM can reconstruct different pixels from
them. The WebP, HEIF and raw-loading sweeps assert their whole checksum on x64 and x86 alone
(`scan_parity_as_recorded`), and there the HEIF sweep holds dav1d to its SSE kernels.

**More files can be swept.** `DIFFRACTOR_SCAN_PARITY_CORPUS` adds folders to seven of them - the PSD, JPEG,
EXIF-reading, Commodore, PNG, WebP and HEIF sweeps. Their files are read as the fixtures are but kept out of the
record: they can find a crash, and never change a checksum.

`test_metadata.c` holds three more sweeps over the fixtures. "Should read photo properties as Diffractor's readers
did" reads every EXIF, IPTC and XMP block into properties, against a record of its own, which
`DIFFRACTOR_PROPERTY_RECORD` writes out. "Should parse every xmp packet whole and cut short" holds each packet to
parse or be refused with libfiles' own error, and "Should read back every xmp packet libfiles writes" holds what
libfiles writes to read back as the same tree; `DIFFRACTOR_XMP_CORPUS` adds folders to both.

## Fixtures

The fixtures are folders of files beside the test program, and the helpers `tests/test_fixtures.h` declares.

| Folder | Holds |
| --- | --- |
| `exe/test` | 51 files - photos, video, audio, a PSD, a raw, sidecars, a ZIP - and four folders; 49 items indexed |
| `exe/test/excluded1` | 18 files tests load by path: deep, HDR and 10-bit pictures, AV1, HEVC, rotated media |
| `exe/test/excluded2` | two JPEGs, which the index leaves out by the wildcard `exclud*2` |
| `exe/test/raw` | a Canon raw and its sidecar |
| `exe/test/retro` | a Commodore 64 disk and a tracker module |
| `exe/test-formats` | BMP, PCX, PGM, PPM, SGI and TGA pictures, which `tools/make_test_images.py` writes |
| `exe/test-generated/jxl` | 22 JPEG XL files, which the JXL sweep alone reads |

`exe/test-formats` holds formats Diffractor decodes but cannot encode, beside `exe/test` rather than in it, since the
count of what `exe/test` holds is asserted. The face tests read libfacedetection's sample photographs from the archive
the build fetches, at the path `df_test_facedetection_folder` gives.

| Helper | What it gives |
| --- | --- |
| `df_test_files_folder` and its kin | the paths of `exe/test`, `exe/test-formats`, `exe/test-generated`, the samples |
| `df_test_temps_next_path` | a new path in the run's folder, `f<N><ext>` |
| `df_test_temps_next_folder` | a new folder in the run's folder, `d<N>-<name>` |
| `df_test_write_file`, `df_test_read_file` | a file written whole, or read whole, up to 256 MiB |
| `df_build_index` | an index over `exe/test`, less `excluded1` and `exclud*2`, its 49 items asserted |
| `df_test_shared_context_get` | that index, made once a run, an empty index, and the gazetteer |
| `df_test_locations` | the run's one gazetteer |
| `df_test_fixture_create` | a view state, an index and a player, with no window ([below](#testing-without-a-window)) |
| `df_test_cancel`, `df_null_status_sink` | a cancel token no test sets; a sink that counts aborts and completions |
| `df_ff_scan_file` and its kin | a file scanned as Inspect scans it, with its thumbnail, after an edit, or turned |
| `df_expected_test_jpg`, `df_expect_metadata` | the metadata `exe/test/Test.jpg` holds, and a check against it |
| `df_extract_properties`, `df_count_search_results` | a file's properties; how many items a search finds |
| `df_make_test_sid_tune` and its kin | a tracker module, a SID tune, a C64 program or disk, made in memory |
| `df_srgb_profile`, `df_display_p3_profile`, `df_matrix_icc_profile` | ICC profiles made in memory |
| `df_mean_channel_difference` | how far apart two pictures are |
| `df_test_create_directory_symlink` | a link to a folder, made by each platform's runner |

The run's folder is `diffractor-test-<pid>-<ms>`, under the private data folder or the base `/test-temp:` names.
A run creates and removes only its own fixture folder. After an interrupted run, remove its verified inactive folder
manually; later runs leave it alone.

## Testing without a window

dd's [applications](../../dd/docs/testing.md#applications) tests views through their events and decisions as pure
functions. Diffractor's means for both run with no window.

- **A view state.** `df_test_fixture_create(t, mode)` sets the [async mode](#async-modes) and makes an empty index
  on the run's gazetteer, a player and a view state, which becomes the one `df_view_state_instance` answers
  (`df_view_state_set_test_instance`). `df_test_fixture_browse` opens a folder, `exe/test` unless another is named, in
  the items view, runs what that posts, and brings the groups and the selection up to date. `df_test_fixture_destroy`
  runs what still waits, frees it all, empties the thumbnail cache and puts the mode back.
- **A player.** `df_make_test_player` and `df_make_test_session` make a player and a session on a null host, whose
  invalidation does nothing and whose posts to the UI thread run at once.
- **Textures.** `df_ui_textures` answers NULL with no window, and a texture's owner then forgets its reference.
- **Repaints, counted.** `df_test_invalidate_count_begin(flags)` and `df_test_invalidate_count_end` count the calls to
  `df_frame_invalidate_view` that match the flags between them, so a test proves what a change repaints.
- **Completion.** `df_search_auto_complete_run_sync` runs the address box's completion and counting pass at once, for a
  test with no window.

### Async modes

`src/df_async.h` runs the application's work in one of three modes, and a test chooses its own.

| Mode | What `df_async_post` and `df_ui_post` do |
| --- | --- |
| `DF_ASYNC_THREADS` | the application's: strands of libdesktop's scheduler, a thread each for the databases |
| `DF_ASYNC_INLINE` | run the task at once, on the caller |
| `DF_ASYNC_DEFERRED` | hold the task until a drain runs it, in the order posted |

In `DF_ASYNC_INLINE` and `DF_ASYNC_DEFERRED` the thread that set the mode is the UI thread, as `df_is_ui_thread`
answers, and the database's and tile database's tasks are dropped unless the test names its databases
(`df_async_set_test_database`, `df_async_set_test_tile_db`); a named tile database's tasks run at once, even in
`DF_ASYNC_DEFERRED`. Setting a mode clears every refusal, and any mode but `DF_ASYNC_DEFERRED` drops what waits
deferred, giving back the blocks its tasks owned. `test_app.c`, `test_app_3.c` and `test_faces.c` use
`DF_ASYNC_THREADS` where a real worker matters. The pool-stop case holds a real serial strand with events and
checks that stopping it discards accepted work without running it, including in the pre-platform isolated runner.

| Seam | What it does |
| --- | --- |
| `df_async_drain(max)` | runs what waits, and what that posts, until none is left or max have run |
| `df_async_drain_ui(max)` | runs the UI posts alone |
| `df_async_run_next(queue)` | in `DF_ASYNC_DEFERRED`, runs the next task waiting on one queue, or answers false |
| `df_async_pending_ui_count` | in `DF_ASYNC_DEFERRED`, counts the UI posts waiting |
| `df_async_defer_queue_for_tests` | in `DF_ASYNC_INLINE`, holds one queue's posts until a drain |
| `df_async_refuse_queue_for_tests` | fails one queue's posts with `DD_LIMIT`, as a full ring does |
| `df_async_refuse_ui_for_tests` | fails posts to the UI thread, as a full mailbox does |

Both drains then deliver the parcels parked when the mailbox refused them (`df_ui_post_parcel`); in `DF_ASYNC_THREADS`,
on the UI thread, they run the UI posts waiting and those parcels. A test that proves work runs off the UI thread calls
`df_async_run_next` on a thread of its own and joins it, as `test_app_3.c`'s completion workers do.

### Decisions as functions

| Function | Decides | Tested in |
| --- | --- | --- |
| `df_should_resume_at` | resume only media over 10 s, more than 2 s from its start and 5 s from its end | `test_av.c` |
| `df_position_to_save` | what closing saves: the last frame's time, or a synchronizing seek's target | `test_av.c` |
| `df_calc_playback_advance` | whether playing moves to the next item, holds or stops | `test_app_3.c` |
| `df_make_search_notice` | the notice over search results, from facts a background pass gathers | `test_view_2.c` |

The notice's facts come from `df_find_search_notice_facts`, which counts searches and reads the index's folders, and
so never runs on the UI thread; the notice is built without them while they are not yet answered.

## The sweep

`tools/sweep_mcp.py` exercises controls and named menu commands exposed by the current MCP session. Run it by hand
in an isolated environment, with a Release or Debug build. Offscreen mode does not isolate native desktop services:

```
python tools\sweep_mcp.py exe\diffractor64.exe
```

| Option | What it does |
| --- | --- |
| `--state <text>` | sweeps only the states whose name holds the text; repeatable |
| `--quick` | runs the commands and menus, but works no other control |
| `--all-parts` | works every part of an element that shows many, each of a calendar's months, not a sample |
| `--report <path>` | writes the report as JSON |
| `--keep` | keeps the collection, the profile and the session's error output |
| `--verbose` | names each action as it is done |

**The session.** The sweep drives an agent session ([mcp.md](mcp.md)) out of sight: `-mcp -mcp-ui:offscreen
-mcp-allow:write,capture`, with a `-profile:` and a `-collection:` it makes in a temporary folder, `df-sweep-*`, and
removes, its window 1280x800. The collection holds five pictures, three dated by XMP and one of those placed, two of
them in a folder; a tune; a Markdown document; and a CSV file. Where a build tree holds libfacedetection's sample
portrait, the collection holds it too and face search is turned on, so the Faces view is swept with a face in it;
otherwise the sweep notes that the Faces view is swept empty.

**The states.** Nineteen: Items with nothing, one picture and all selected; the picture, the tune and the document
shown; the Explore and Faces views; and each task with the picture selected - `tool_sync`, `tool_import`,
`tool_locate`, `tool_tag`, `tool_rename`, `tool_convert`, `tool_edit_metadata`, `tool_adjust_date`, `tool_edit`,
`tool_movie` and `options`. The sweep discovers commands and controls through `ui_controls`, reads open menus from
`ui_state.menu`, and uses `menu_respond` for enabled named rows. It uses `ui_input` to open a context menu on the
fixture photo. It types into edits, sets slider values, and toggles checks. Of the parts an element shows many of,
it samples the first, middle and last. It restores the view, selection, and visible checked options between
actions, and leaves a view holding unsaved work without saving.

**The checks.** After each action the process lives, its answer is no error, the window settles within 30 s, the log
holds no new error, and a dialog or menu that opened is described, then cancelled. As each state begins and ends, the
window draws: a screenshot shows more than two colours. Each failure is a finding; a process that ends or stops
answering is one too, and the session restarts and enters the state again.

**What is not pressed.** What acts outside the window - on the clipboard, the Recycle Bin or Trash, the user's Pictures
folder, the desktop background, a drive, a printer or a scanner, the system's file browser, properties or share sheet,
a web browser, another program or the network - and exit, which ends the session. It also leaves dialog actions,
unnamed menu rows, nested rows not exposed by the controls, and file operations using unspecified paths unpressed.
The language menu is skipped. Minimize, maximize and restore are run once, at the end.

**The end.** The sweep reads `coverage`, closes the session's input, which must end it with 0, and prints its state and
action counts, seconds, restarts and findings; the last session's distinct `command_run` names and successful `ui_act` calls; and
known skips with reasons. Those counters do not include menu choices or input gestures and are not percentages of the
app's features. The sweep exits 1 on any finding.

## The long ASan runs

Two AddressSanitizer runs are made by hand on Windows, before a release or after a change to decoding, indexing or
saving. Each takes hours, and CI makes neither. [tools/asan_run.py](../tools/asan_run.py) is both:

| Command | Does | Leaves |
| --- | --- | --- |
| `.\dd.ps1 asan-read <folder>` | indexes a real collection and views a sample of it, unable to change it | `tmp\asan-read` |
| `.\dd.ps1 asan-write` | the unit suite, both agent checks and [the sweep](#the-sweep), on files they make | `tmp\asan-write` |

**Windows keeps the promise, not Diffractor.** Before it starts anything, the script lowers its own process to low
integrity, which every program it starts inherits. Windows then refuses them any write outside the run's folder under
`tmp`: to the collection, the user's profile or the registry. A job object also takes the clipboard, the system's
settings and ending the session from them, and ends whatever is left when the script ends. So neither run needs a
machine of its own.

`asan-read` then opens every file and folder of the collection for writing, which changes nothing, and starts only if
Windows refuses each one. Windows doesn't enforce integrity on a network share, so one is turned away. Afterwards it
compares every name, size, time and attribute with what they were. Reading can still move a file's last-access time.

| `asan-read` option | Effect |
| --- | --- |
| `--per-folder N` | views N files of each type in each folder: 1 unless given, 0 for every file, -1 for none |
| `--faces` | also looks for faces, which decodes every photo |
| `--minutes N` | stops that long after indexing |

A fault or a hang is recorded with the file it was at, and a new session carries on after it. `report.json` holds the
findings, and `stderr-N.txt` each session's ASan report. Soon after indexing, Diffractor hashes the pictures for
duplicates, one at a time; viewing waits for that, hours for a large collection, and past six it is a finding.
`asan-write --only sweep` runs one of its checks. FFmpeg's own code isn't instrumented, so neither run finds a fault
that stays inside it. `tools/asan-windows.supp` lists the faults known to be Windows' own, which neither run reports,
nor `.\dd.ps1 asan`.

## The Windows 7 import check

The installer edition - the Release `diffractor32.exe` and `diffractor64.exe`, and the DLLs shipped beside them - runs
on Windows 7 SP1, where one missing import stops the program before it starts. A new call, a library or the compiler's
runtime can bring one in, and no build or test notices. `tools/check_windows7_imports.py` lists each binary's imports
with dumpbin, delay-loaded and by ordinal too, and fails on any that `tools/windows7-exports.txt` does not list as one
Windows 7 SP1 exports:

```
python tools/check_windows7_imports.py exe/diffractor64.exe
python tools/check_windows7_imports.py --list exe/diffractor32.exe
```

It checks each binary named and every DLL in its folder, and `--list` prints every import too. dumpbin comes from the
path, or else from the Visual Studio the build uses, which `tools/dd.py` finds.

| Exit | Means |
| --- | --- |
| 0 | every import is one Windows 7 SP1 exports |
| 1 | an import the list lacks, a binary dumpbin lists no imports for, or no dumpbin |
| 2 | a binary not found, or dumpbin unable to read one |

An import the list lacks is looked at before it ships: one Windows 7 SP1 has, whose documentation names Windows 7 or
earlier as the minimum client, is added to the list; one it lacks is reached through `GetProcAddress` instead, or kept
out of the installer edition. The Store build, which needs Windows 10, is not checked, and passing is not
certification: a function found through `GetProcAddress`, and how each behaves on Windows 7, are not seen. The CTest
check `windows7-imports` proves the script on canned dumpbin listings.

## Where this lives

| Part | Where |
| --- | --- |
| The checks, and the test program's sources | `CMakeLists.txt` |
| The presets and commands | `CMakePresets.json`, `dd.ps1`, `dd`, `tools/dd.py` |
| The vendored headers' and allocation checks | `cmake/dd-h.cmake`, `cmake/alloc-sites.cmake` |
| The entry, the options and the runner | `tests/test_main.c`, `tests/test_runner.h`, `tests/test_runner.c` |
| Each platform's suites and stacks | `tests/test_runner_win.c`, `tests/test_runner_linux.c` |
| The checks a test makes | `tests/dd_test.h`, `tests/test.h` |
| The leak tracer | `tests/test_leaks.c` |
| The fixtures and the headless view state | `tests/test_fixtures.h`, `tests/test_fixtures.c` |
| The fixture folders | `exe/test`, `exe/test-formats`, `exe/test-generated` |
| The parity sweeps | `tests/test_files_2.c`, `tests/test_metadata.c` |
| The async modes and their seams | `src/df_async.h` |
| The test's view state, and lent items | `src/model.h`, `src/model_items.h` |
| Decisions tested as functions | `src/av_player.h`, `src/util_interfaces.h`, `src/view_items.h`, `src/app_search.h` |
| The lint and its proof | `tools/lint_repo.ps1`, `tools/lint_repo_selftest.ps1` |
| The agent session check and the sweep | `tools/test_mcp_session.py`, `tools/sweep_mcp.py` |
| The Windows 7 import check | `tools/check_windows7_imports.py`, `tools/windows7-exports.txt` |
| The Control Flow Guard table check | `tools/check_cfg_targets.py` |
| The format fixtures' writer | `tools/make_test_images.py` |
| What static analysis reads | `.csa.psd1` |
