# Diffractor Codebase

Diffractor is a C++20 photo, video and audio organizer for Windows, with a Linux build that runs but does not yet ship. Its interface is libdesktop's, drawn with Direct3D 11 or the software renderer; SQLite holds a rebuildable index; libfiles reads and writes media files and their metadata, and FFmpeg decodes audio and video.

## Primary design drivers

Two product requirements, owned by [design](docs/design.md#primary-design-drivers): **fast, lightweight performance** - start and respond quickly, scale to large collections, bound resource use, keep expensive work off the UI thread - and **a clear [user mental model](docs/design.md#user-mental-model)** - predictable scope, contents, target, effect and recovery, with no hidden state or context-dependent surprises. Make tradeoffs explicit, and validate behavior and performance where affected.

## Start here: route the task before reading anything

Find the row matching the concrete behavior, symbol or file; read that document's named section, open the listed source, and run the listed check. Do not read unrelated documents for context.

| If the task is about | Read | Code | Narrowest check |
|---|---|---|---|
| Query parsing, results, address box, autocomplete | [design](docs/design.md#navigation-and-search) | [model_search.cpp](src/model_search.cpp), [model_tokenizer.h](src/model_tokenizer.h), [app_search.h](src/app_search.h), [model_index_summary.cpp](src/model_index_summary.cpp) | `/test:*search*` |
| Indexing, the database, thumbnails, hydration | [implementation](docs/implementation.md#index-search-and-database) | [model_index.cpp](src/model_index.cpp), [model_db.cpp](src/model_db.cpp), [model_postings.h](src/model_postings.h), [model_search_index.cpp](src/model_search_index.cpp) | `/test:*index*`, `/test:*thumbnail*` |
| Collection membership, duplicates, presence | [collections](docs/collections.md) | [model_index.cpp](src/model_index.cpp), [model_index_duplicates.cpp](src/model_index_duplicates.cpp), [app_settings.cpp](src/app_settings.cpp), the declared roots in [app_workers.cpp](src/app_workers.cpp)'s `index_folders` and [app.cpp](src/app.cpp)'s `parse_more_folders`, [model_related.h](src/model_related.h) | `/test:*collection*`, `/test:*duplicate*`, `/test:*presence*` |
| Zoom, pan, the navigator, panorama projection | [zoom](docs/zoom.md) | [model_zoom.h](src/model_zoom.h), [view_media.h](src/view_media.h), [ui_panorama.h](src/ui_panorama.h) | `/test:*zoom*`, `/test:*panorama*` |
| Places, distance, map, globes, Explore, visits, tiles | [locations](docs/locations.md); Explore's timeline is [design](docs/design.md#explore)'s | [model_locations.cpp](src/model_locations.cpp), [model_visits.cpp](src/model_visits.cpp), [model_explore.cpp](src/model_explore.cpp), [view_explore.cpp](src/view_explore.cpp), [ui_map_common.h](src/ui_map_common.h), [ui_globe.h](src/ui_globe.h), [model_tile_cache.cpp](src/model_tile_cache.cpp) | `/test:*location*`, `/test:*visit*`, `/test:*globe*`, `/test:*explore*`, `/test:*tile*` |
| Reading or writing a media file, staging, sidecars, rollback | [file I/O](docs/file-io.md) | [files.cpp](src/files.cpp), [app_util.cpp](src/app_util.cpp) | `/test:*sidecar*`, `/test:*collision*` |
| Which tag a property is read from or written to | [metadata](docs/metadata.md) | [files.cpp](src/files.cpp)'s `apply_properties`, [metadata.cpp](src/metadata.cpp), [model_property.cpp](src/model_property.cpp) | `/test:*metadata*`, `/test:*tag*` |
| Image budgets, colour, video and HDR, subtitles, device loss, graphics fallbacks | [rendering](docs/rendering.md); the draw backends are libdesktop's [render.md](https://github.com/ZacWalk/libdesktop/blob/main/docs/render.md) | [av_format.cpp](src/av_format.cpp), [platform_win_av.cpp](src/platform_win_av.cpp), [av_subtitle.cpp](src/av_subtitle.cpp), [model.cpp](src/model.cpp)'s `texture_state`; libdesktop's [d3d11.cpp](https://github.com/ZacWalk/libdesktop/blob/main/src/render/win/d3d11.cpp), [software_context.cpp](https://github.com/ZacWalk/libdesktop/blob/main/src/render/software_context.cpp) and [surface.cpp](https://github.com/ZacWalk/libdesktop/blob/main/src/core/surface.cpp) | `/test:*surface*`, `/test:*colour*`, `/test:*video*`, `/test:*audio*` |
| The selection panel: form, content, order, density | [selection controls](docs/selection-controls.md) | [view_items.cpp](src/view_items.cpp), [ui_controls.h](src/ui_controls.h), libdesktop's [ui/elements.h](https://github.com/ZacWalk/libdesktop/blob/main/include/libdesktop/ui/elements.h) and [flex.cpp](https://github.com/ZacWalk/libdesktop/blob/main/src/ui/flex.cpp) | `/test:*selection*`, `/test:*layout*` |
| Tile geometry, scrolling, list layout | [design](docs/design.md#application-structure) | [view_items.h](src/view_items.h), [view_list.h](src/view_list.h), libdesktop's [flex.cpp](https://github.com/ZacWalk/libdesktop/blob/main/src/ui/flex.cpp) | `/test:*layout*`, `/test:*scroll*` |
| Command availability, targeting, keyboard | [design](docs/design.md#command-availability) | [app_toolbar.cpp](src/app_toolbar.cpp)'s `update_button_state` (availability) and `default_keyboard_accelerators` (keys), [app_commands.cpp](src/app_commands.cpp) (handlers, menus), [app_commands.h](src/app_commands.h) | `/test:*command*`, `/test:*key*`, `/test:*selection*` |
| Edit: photo adjustments; a video's or sound file's lossless trim, sound removal and turn | [design](docs/design.md#metadata-editing-and-files); writing is [file I/O](docs/file-io.md#writing)'s | [view_edit.cpp](src/view_edit.cpp), [media_edit.cpp](src/media_edit.cpp), [av_format.cpp](src/av_format.cpp)'s `av_remux` | `/test:*edit*`, `/test:*trim*` |
| SID tunes and their length, tracker modules, the Commodore 64 | [design](docs/design.md#selection-and-viewing) | [av_sid.cpp](src/av_sid.cpp), [ui_sid.cpp](src/ui_sid.cpp), [av_tracker.cpp](src/av_tracker.cpp), [ui_tracker.cpp](src/ui_tracker.cpp), [ui_c64.cpp](src/ui_c64.cpp); the machine and a tune's render and length are lib64's `lib64/host` | `/test:*SID tune*`, `/test:*monitor*`, `/test:*tracker*`, `/test:*Commodore*` |
| A guided operation: Rename, Import, Sync, Convert, Metadata, Date | [design](docs/design.md#guided-operations) | [view_rename.cpp](src/view_rename.cpp), [view_import.cpp](src/view_import.cpp), [app_import_batch.cpp](src/app_import_batch.cpp), [view_sync.cpp](src/view_sync.cpp), [view_batch.cpp](src/view_batch.cpp) | `/test:*rename*`, `/test:*import*`, `/test:*sync*` |
| Movie mixer: timeline, project files, rendering, YouTube Shorts, checking and rendering without the window | [movie](docs/movie.md) | [model_movie.cpp](src/model_movie.cpp), [view_movie.cpp](src/view_movie.cpp), [view_movie_audio.cpp](src/view_movie_audio.cpp), [app_movie_batch.cpp](src/app_movie_batch.cpp), [av_movie_writer.cpp](src/av_movie_writer.cpp) | `/test:*movie*`, `/test:*YouTube*` |
| Agent sessions over MCP, their tools, `-tool:`, screenshots, recording, tutorial scripts | [agents](docs/agents.md) | [app_mcp.cpp](src/app_mcp.cpp), [app_mcp_tools.cpp](src/app_mcp_tools.cpp), [app_mcp_ui.cpp](src/app_mcp_ui.cpp), [app_mcp_faces.cpp](src/app_mcp_faces.cpp), [app_tutorial.cpp](src/app_tutorial.cpp), [app_record.cpp](src/app_record.cpp) | `/test:*agent*`, `/test:*shows work*`, `/test:*recording*`, `python tools/test_mcp_session.py exe/diffractor64-d.exe`, `python tools/sweep_mcp.py exe/diffractor64.exe` |
| Faces: names in face regions, face search over pictures and video key frames, the store and comparisons, the face book and its database, people and groups, face terms, the Faces view, faces on a picture or video | [faces](docs/faces.md) | [model_faces.cpp](src/model_faces.cpp), [model_faces_search.cpp](src/model_faces_search.cpp), [model_faces_book.cpp](src/model_faces_book.cpp), [model_db_faces.cpp](src/model_db_faces.cpp), [model_faces_groups.cpp](src/model_faces_groups.cpp), [view_faces.cpp](src/view_faces.cpp), [view_faces_actions.cpp](src/view_faces_actions.cpp), [ui_elements.cpp](src/ui_elements.cpp)'s `picture_faces`, [av_format.cpp](src/av_format.cpp)'s `read_key_frame` and `av_decode_key_frame`, [metadata.cpp](src/metadata.cpp)'s `apply_face_names` | `/test:*face*`, `python tools/test_mcp_session.py exe/diffractor64-d.exe` (its faces sessions) |
| A crash report, dump, or symbolization | [crash investigation](docs/crash.md) | [app.cpp](src/app.cpp)'s `app_frame::crash`, libdesktop's [process.cpp](https://github.com/ZacWalk/libdesktop/blob/main/src/platform/win/process.cpp), [util_crash_files_db.h](src/util_crash_files_db.h) | see [crash](docs/crash.md) |
| Where a test belongs, or why the suite is arranged this way | [testing](docs/testing.md) | `src/test_*.cpp` | `.\dd.ps1 test` |
| Building, testing and packaging: dd, its presets, the tests CTest runs, Diffractor's own commands | [README](README.md#building), [testing](docs/testing.md), [third-party](docs/third-party.md#build-tools) | [dd.psd1](dd.psd1), [CMakePresets.json](CMakePresets.json), the tests at the end of [CMakeLists.txt](CMakeLists.txt), [tools/diffractor.ps1](tools/diffractor.ps1), [tools/dd-project.ps1](tools/dd-project.ps1), [tools/dd.py](tools/dd.py) | `pwsh -File tools/test_headless_cli.ps1`, `.\dd.ps1 doctor`, `.\dd.ps1 commands` |
| Translated text, catalogs, plural forms | [testing](docs/testing.md) | [app_text.cpp](src/app_text.cpp), [app_validate_po.cpp](src/app_validate_po.cpp), `exe/languages` | `/test:*plural*`, `/validate-po`, `python tools/check_translations.py` |
| Upgrading a fetched dependency or moving a pin | [third-party](docs/third-party.md) | [dd-dependencies.json](cmake/dd-dependencies.json), `cmake/vendored`, `cmake/Diffractor*.cmake` | `.\dd.ps1 test` |
| Portability, the platform boundary, the Linux build | [Linux port](docs/linux.md) | libdesktop's [platform.h](https://github.com/ZacWalk/libdesktop/blob/main/include/libdesktop/platform.h), [render.h](https://github.com/ZacWalk/libdesktop/blob/main/include/libdesktop/render.h), libdesktop's [Linux backend](https://github.com/ZacWalk/libdesktop/tree/main/src/platform/linux), [platform_linux_app.cpp](src/platform_linux_app.cpp) | `python3 tools/dd.py build`, then `python3 tools/dd.py test`, on Linux or in WSL, as `.github/workflows/linux.yml` runs them |

`/test:` filters match the test **name**, case-insensitively, not the file. Every filter above is verified to match; one matching nothing fails rather than passing silently. Build Debug with `.\dd.ps1 build debug`, then run `.\exe\diffractor64-d.exe /test:*zoom* | Out-Host`: the pipe makes PowerShell wait for the exit code.

## Information ownership

GitHub issues and releases own work, status, discussion, follow-up and release history, except the next release's plan, which its own document tracks until it ships. Source owns exact APIs, enums and file lists. Private planning lives in `docs/future/`, which git ignores: nothing tracked links to it or copies from it. Every other subject has exactly one owning document:

| Document | Owns |
|---|---|
| [design](docs/design.md) | Durable user concepts and behavior: the user mental model, targeting and command availability, and view, mode and presentation naming |
| [implementation](docs/implementation.md) | Architecture and source organization, data flow, threading, ownership, invalidation, index/search internals |
| [crash investigation](docs/crash.md) | Crash report contents, symbol store and debugger setup, dump symbolization, attributing a fault to a cause |
| [testing](docs/testing.md) | The test taxonomy: which subject file owns which test, what the runner enforces, fixtures, and headless test boundaries |
| [collections](docs/collections.md) | The collection: membership, what it earns, and its edge |
| [locations](docs/locations.md) | Places, location search, distance, map-driven queries, visits |
| [metadata](docs/metadata.md) | Property-to-tag mapping across XMP, EXIF, IPTC and container tags |
| [file I/O](docs/file-io.md) | Read and write paths: decode ladder, staging, patching, sidecars, backups, rollback, failure contract |
| [rendering](docs/rendering.md) | What Diffractor draws through libdesktop's renderer: image budgets, presentation, video and hardware decode, HDR, subtitles, its own software rasterisers, and graphics fallbacks |
| [zoom](docs/zoom.md) | The zoom model, laws, rendering tiers, input, and navigator |
| [selection controls](docs/selection-controls.md) | The selection panel: form classification, content, ordering, density, responsive behavior |
| [movie](docs/movie.md) | Movie mixer: the timeline document of photos, videos, audio files and text screens, trims, captions and crossfades, the `.dfv` project file, video encoding, and checking and rendering projects without the window |
| [agents](docs/agents.md) | Agent sessions over MCP: starting one, what it may do, its window, long work and dialogs, the tools, tutorial videos, screenshots, and `-tool:` |
| [faces](docs/faces.md) | The people files name, face search (finding, embedding and comparing faces), the face book of what the user says of them, people and groups, the Faces view, and saving names to files |
| [third-party](docs/third-party.md) | Fetched dependencies and their pins, the outbound licence they constrain, the upgrade procedure, and the integration constraints an upgrade must keep |
| [Linux port](docs/linux.md) | Current Linux support, the platform boundary, unsupported surfaces, and build behavior |
| [next release](docs/v-1.27.5.md) | The plan for 1.27.5 until it ships: the changes in the tree, the planned work, the release tasks, and how the release is verified |
| [README](README.md) | Product overview, build prerequisites, command line, and the licence Diffractor is released under |

Move information to its owner; link rather than duplicate volatile detail. `tools/lint_repo.ps1` fails when a document has no owner row, a link does not resolve, or a `src/` path a document names no longer exists.

Each document ends with a **Where this lives** section naming the source that implements it: routing, not API documentation - files and stable symbols, never signatures or enumerations, which the source owns.

## Source directory map

Start from the concrete failing behavior, symbol, test or file and route to the owning prefix in `src/` - `app*`, `view*`/`ui*`, `model*`, `files*`/`metadata*`, `media_edit.cpp`, `av*`, `render*`, `platform*`, `crypto*`, `util*`, `test*`, each described in [implementation](docs/implementation.md#source-organization)'s table; do not scan unrelated modules for general context. The draw backends and surfaces are libdesktop's render module.

Diffractor's `df::` and `str::` are its own types. Four sibling libraries supply the rest, each pinned in its own `cmake/` module:

- **libdesktop** ([DiffractorLibdesktop.cmake](cmake/DiffractorLibdesktop.cmake)): the `core::` vocabulary in `libdesktop/core.h`; OS services and the application loop in `platform::`/`libdesktop/platform.h`; drawing backends and counters in `render::`/`libdesktop/render.h`; frames, controls, menus and text views in `ui::`/`libdesktop/ui.h`, with headless fakes in `libdesktop/ui/test_support.h` and syntax highlighters in `libdesktop/ui/syntax.h`.
- **libfiles** ([DiffractorLibfiles.cmake](cmake/DiffractorLibfiles.cmake)): scanning, decoding and encoding stills, scanning audio and video containers, and reading and writing EXIF, IPTC and XMP. `files.cpp` and `metadata.cpp` are Diffractor's side of it.
- **lib64** ([DiffractorLib64.cmake](cmake/DiffractorLib64.cmake)): the Commodore 64 emulator and its media (`lib64/*.h`), and its host library (`lib64/host/*.h`), shared with ImageWalker: the machine run live and SID tunes rendered and measured over libdesktop. It plays SID tunes (`av_sid.cpp`), lists what a disk, tape, cartridge or program file holds (`files.cpp`, `ui_c64.cpp`), and runs its program in the media pane (`model.cpp`'s `start_c64`, `ui_c64.cpp`).
- **libmug** ([DiffractorLibmug.cmake](cmake/DiffractorLibmug.cmake)): face detection and recognition, on libfiles' Highway. `model_faces.cpp` is Diffractor's side of it, and `model_faces_search.cpp` runs it over the collection.

A sibling checkout at `..\libdesktop`, `..\libfiles`, `..\lib64` or `..\libmug` is built instead of the pin whenever it exists, so a local edit there reaches this build at once while isolated CI builds the pin. Change one of them in its own repository, under its own AGENTS.md. A green sibling build does not validate a release pin: before release, follow the [pinned build check](docs/third-party.md#upgrade-procedure).

Editing a file under `src/` also loads the matching rules in [.github/instructions](.github/instructions) - threading, rendering, view, test and platform detail at the point it applies - and editing a document loads the documentation rules. Four recurring workflows are `.github/prompts/` slash commands: `/change-behavior`, `/add-test`, `/triage-crash` and `/upgrade-dependency`.

## Working rules

- Build and validate with dd, vendored unmodified as `dd.ps1` and `.dd/`, with its revision and hashes in [dd-upstream.json](docs/dd-upstream.json): never edit either. `.\dd.ps1 build debug` builds `exe\diffractor64-d.exe` and `.\dd.ps1 build release` `exe\diffractor64.exe`, each in its own tree under `build/`, from `CMakePresets.json`. `.\dd.ps1 test --label headless` builds both and runs the checks the end of `CMakeLists.txt` registers ([testing](docs/testing.md#the-suite)): all of them in Release, and all but the unit tests in Debug, where those outlast the ten minutes dd gives a CTest run - `ctest --preset debug -L unit` runs them in an existing Debug build. `--label unit` runs the unit tests and `/validate-po` alone, and `.\dd.ps1 test` adds dd's window smoke test. The builds take the sibling checkouts in, so a test run after editing one rebuilds what changed.
- Diffractor's own commands ([README](README.md#building)) are dd project commands: `dd.psd1` declares them and `tools/dd-project.ps1` runs them through `tools/diffractor.ps1`. `desktop`, `store`, `bump-build` and `bump-ver` raise the build number in `src/app.cpp`, `installer/diff.nsi`, `exe/AppxManifest.xml` and the Windows resource and manifest (`--no-bump true` keeps it for `desktop` and `store`): use them only to cut a build. `tools/dd.py` builds what dd does not - the 32-bit and Store binaries, and everything on Linux - but on Windows the x64 binaries are dd's alone, packaging's included: a second tree linking one in `exe/` would read the incremental link state the first left beside it. CMake is the only build description on both platforms. App source belongs in `src/`, temporary output in `tmp/`.
- Style: C and C++ follow the repository's `.clang-format` (tabs, Allman braces, 120 columns). `.\dd.ps1 fmt` runs `clang-format` over `src/` when one is on `PATH` - Visual Studio installs it in `VC\Tools\Llvm\x64\bin` - and `--dry-run` lists the files without formatting them; `.clang-format-ignore` lists the generated files it skips, and hand-aligned tables sit between `// clang-format off` and `// clang-format on`. Diffractor's own code builds without a warning at `/W4` and GCC's `-Wall`, in Debug and Release - fix a warning rather than suppress it - while vendored targets build at `/W0` (`-w`). `.clang-tidy` holds the static-analysis checks; where a finding is wrong, a `// NOLINTNEXTLINE(check)` says why.
- **Platform: [lint]** system, OS, Windows API and other platform-specific code exists only in `platform*` files or libdesktop; other modules use its abstractions, and the entry point, `main` in `app.cpp`, is the same on every platform. Windows headers and handle types appear only in `platform*` files and `test_platform_win.cpp`, apart from the entry points in `app.cpp`; the lint catches the common ones, not every one.
- **Purpose: [lint]** every `src/*.h` and `src/*.cpp` file states its scope in a `// Purpose:` comment on its first lines: read it before the file, and keep it accurate when you modify the file.

## Behavior changes

A change is a behavior change when anything a user can observe differs: what a view shows, a command's target, availability or effect, recovery, timing, or the pixels - whichever layer it is made in, rendering and performance changes included. Before editing one, read the owning document from the routing table, and keep [design](docs/design.md)'s rules for targets, preview-before-run, collisions, recovery and navigation restoration; update the owning document in the same change. Where design.md does not decide a behavior, ask the owner rather than inventing a state, an alias or a target. `/change-behavior` walks through it.

## Iteration and loop protocol

1. After each substantive edit, run the narrowest relevant check before editing again: the routing table's filter, otherwise a focused compile or lint. `pwsh -File tools/lint_repo.ps1` is the cheapest check here and catches boundary violations a passing test cannot see.
2. Cap one failing check or hypothesis at three correction attempts. After the third failure, HALT and report the hypothesis, attempts and exact failure, and request guidance; cosmetic changes do not reset the count.
3. If an edit breaks unrelated modules, remove only your own causal changes before changing approach. Preserve user work: never use blanket `git checkout`, `git reset` or file replacement.
4. Once the owner, a falsifiable hypothesis and a discriminating check are known, stop exploring: edit and validate.

## Strict code anti-patterns

Rules marked **[lint]** are enforced by `tools/lint_repo.ps1` and fail `.\dd.ps1 test`; the rest are review rules.

- **Threads: [lint]** no application `std::thread`: use `async_strategy` or an existing queue, or `platform::start_thread` for a long-running loop of the application's own - a player's, an emulator's. Direct threads are limited to `platform*` glue and focused concurrency tests.
- **Thread ownership: [lint]** a worker's result is published whole - clone it, finish every field, then replace the pointer; never `const_pointer_cast` to write through a shared one.
- **Locks:** no I/O, SQLite, decoding, callbacks, sorting, or large or unbounded allocations under an index lock.
- **UI thread:** no filesystem, database, decoding, indexing, hashing, querying, thumbnail, map or network work.
- **Invalidation:** Paint functions never access SQLite or scan files, directly or indirectly; they request Source work.
- **Database: [lint]** `sqlite3_*` appears only in `model_db*`, `model_tile_cache*` and tests.
- **Dependencies:** third-party archives are fetched at the pins in `cmake/dd-dependencies.json`, and libdesktop, libfiles, lib64 and libmug at the revisions in their `cmake/Diffractor*.cmake` modules; none is patched. Change behavior in owned wrappers or build configuration, and a version by moving its pin.
- **Cache keys:** a key carries every input its cached value depends on; one that omits an input silently serves one caller's value to another.
- **Argument order: [lint]** one call must not both capture a variable by copy, for a lambda, and `std::move` that variable into another argument. Argument evaluation order is unspecified - MSVC goes right to left - so the lambda can capture an emptied value, and the fault surfaces only when the callback runs. Give the lambda its own statement. Moving inside the lambda's body, or an init-capture such as `[f = std::move(f)]`, is correct and not reported.
- **Absent handles: [lint]** a `ui::frame_ptr` member that can be unset is reached only through its `frame()` accessor, which answers `ui::no_frame()` when there is no window - `view_host::frame()` and every `ui::frame_host` do - and callers do not test it; a raw `_frame->` on such a member is the defect, and a member guarded at some call sites and dereferenced at others already has it. A dialog's own frame is never unset and is used directly; `ui_dialog.h` holds both kinds under the name `_frame`, so it is reviewed rather than linted.
- **One definition: [lint]** a class is defined in one source file. Two same-named classes outside anonymous namespaces are one class to the linker, which keeps one vtable for both, so objects of one silently run the other's code. A class used only in its own file goes in an anonymous namespace.
- **Existence is not visibility:** never bind a handle's lifetime to whether the thing is on screen. A hidden panel still populates, counts, ticks and invalidates, so attach it unconditionally and gate only the repaint.
- **Animation:** alpha fades are disabled in CPU software rendering mode (`render::animations_enabled()`, which the renderer sets); never bypass the gate or animate alpha outside `ui::animate_alpha`.
- **Exceptions:** every `catch` propagates, logs, returns a bounded error, or implements a documented bounded fallback; no unexplained swallowing.

## Post-flight checklist

Before completion, verify every applicable item:

- [ ] `pwsh -File tools/lint_repo.ps1` passes.
- [ ] Narrowest relevant tests pass; run `.\dd.ps1 test` for shared behavior or release completion.
- [ ] Modified source retains accurate `// Purpose:` comments.
- [ ] A behavior change is described in its owning document, and a modified document's **Where this lives** anchors still name files that exist and implement what the section describes.
- [ ] The diff is task-only and preserves user work.
- [ ] The final response lists checks, outcomes, and unavailable/skipped checks accurately.