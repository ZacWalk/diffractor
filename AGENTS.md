# Diffractor

Diffractor (`df_`) is a C17 photo, video and audio organizer for Windows, with a Linux beta (Flatpak and Debian).
Follow [dd's shared rules](../dd/README.md). Prefer a fast, lightweight app and a predictable
[user mental model](docs/product.md#user-mental-model): make scope, target, effect and recovery clear.

## Commands

Run from the repo root: `.\dd.ps1` in PowerShell or `./dd` on Linux. macOS is not supported.

| Task | Command |
| --- | --- |
| Build Debug and Release | `.\dd.ps1 build` (`debug` or `release` for one) |
| Headless checks **in isolation** | Windows `.\dd.ps1 test-debug` omits the long unit suite; `test-release` or `test` runs all checks |
| Debug unit suite **in isolation** | `ctest --preset debug -R '^diffractor\.unit$'` |
| Sanitizers **in isolation** | `.\dd.ps1 asan` |
| ASan over a real collection, read only (hours, Windows) | `.\dd.ps1 asan-read <folder> --faces` |
| ASan over everything that writes, confined (hours, Windows) | `.\dd.ps1 asan-write` |
| Format / lint | `.\dd.ps1 fmt` / `pwsh -File tools/lint_repo.ps1` |
| Linux as CI does | `python3 tools/dd.py build --config Release`, then `python3 tools/dd.py test` **in isolation** |
| Agent session / sweep **in isolation** | `python -B tools\test_mcp_session.py exe\diffractor64-d.exe ..\libdesktop\tools` / `python tools\sweep_mcp.py exe\diffractor64.exe` |
| Run (normal / software rendering) | `.\dd.ps1 run` / `.\dd.ps1 cpu` |

On Windows, these two audited paths don't start the desktop:

```powershell
.\exe\diffractor64-tests-d.exe "-test-isolated:Should parse command line" | Out-Host
.\dd.ps1 test-debug -R '^diffractor\.(dd-h|alloc-sites|lint)$' --output-on-failure
```

`-test-isolated:` accepts one exact name from `tests/test_runner.c`. In isolation, run matching cases with
`.\exe\diffractor64-tests-d.exe /test:*zoom* | Out-Host`; `/test:` matches `name` or `suite.name` and fails on no match.
Pipe the GUI test exe so PowerShell waits; check `$LASTEXITCODE`. See [test commands](docs/testing.md#presets-and-commands).
Headless, `-profile:` and `-collection:` do not isolate native clipboard or settings. Run ordinary tests and agent
sessions only where those services are isolated too.

## Layout

`df_base.h` owns app types, `df_async.h` queues and `main.c` entry. `model_*` has no UI; `platform_*` fences OS calls.
`tests/test_fixtures.h` owns the detached fixture and temporary paths. Translations live in `exe/languages`.
`DD_SIBLINGS` uses adjacent libdesktop, libfiles, lib64 and libmug, else the pins in `cmake/dd-dependencies.json`.
A green sibling build does not validate its pin; change each library in its own checkout under its own rules.

## Rules

- **Ownership and queues:** The UI owns views and `df_texture_state`; hand work to strands, serialize each disk's reads,
  and run SQLite on `DF_QUEUE_DATABASE` or `DF_QUEUE_TILE_DB` only. See [queues and strands](docs/design.md#queues-and-strands).
- **Lifetime is not currency:** Post whole blocks with `df_async_post_owned`/`df_ui_post_owned`, not mutable state.
  Keep IDs, not pointers, when an owner can die. Check generation, tag or `df_latest` on receipt before applying.
  Guard UI-only work with `df_is_ui_thread()`; see [currency and cancellation](docs/design.md#currency-and-cancellation).
- **Keep UI and locks fast:** No slow work on the UI; painting never reads SQLite or disk. Refused posts release
  the parcel or clear the flag without spinning. No I/O, callbacks, sorting or large allocations under a lock.
  A cache key includes every input; document new locks in [shared data](docs/design.md#shared-data).
- **Linted boundaries:** SQLite only in `model_db*` and `model_tile_cache*`; system calls in `platform*` and the
  platform test/runner files. Post work with `df_async_post`; real-time loops use `sys_thread_start`. One definition
  per struct/union/enum; each file in `src/` and `tests/` starts with a true `// Purpose:` comment.
- **Errors:** Handle `dd_status`; discard it only with `(void)` and a reason. `LD_CHECK` is for invariants, not input.
  No `goto` or frames over 16 KB. See [C rules](../dd/docs/c.md#errors-and-checks).
- **Commands and panes:** `pf_capabilities` describes support at runtime; hide unsupported commands with
  `df_command_visible`, dim ineligible targets with `df_command_enabled`. Hidden panes still load, tick and invalidate.
- **Rendering:** Software matches GPU output, draws popups/dialogs and takes over on device loss. Fades use
  `df_animate_alpha`, gated by `df_render_animations_enabled()` ([resilience](docs/rendering.md#resilience)).
- **Behavior:** Use [product terms](docs/product.md): known target, preview before a run, explicit collision policy,
  refresh without navigating. Update the owning document with any visible change, including pixels or timing.
- **Tests and crashes:** Place tests by subject with an issue comment and private fixture paths, and see them fail
  before passing. Do not add to the indexed `exe/test` corpus; path-loaded fixtures go in `exe/test/excluded1`.
  [Testing](docs/testing.md#fixtures) owns fixture rules. Read and classify a [crash report](docs/crash.md) before editing.

## Boundaries

- **Always:** Run the narrowest check after each edit. After three failed attempts at one check, stop and report the hypothesis,
  attempts and failure. Keep [ImageWalker 3.0](../dd/docs/apps.md#diffractor-and-imagewalker) in step: change and test the
  equivalent `src30` files in the same task, or explain the difference. Shared reusable controls go in libdesktop.
- **Ask first:** Undecided product behavior; new thread, lock or queue; schema or settings key; file format,
  public library header, dependency pin or sibling edit. Dependencies are not patched ([procedure](docs/third-party.md#upgrade-procedure)).
- **Never:** Touch ImageWalker `src10`/`src2x` for parity; edit [vendored dd files](../dd/docs/dd-h.md#changing-it);
  use packaging verbs (`desktop`, `store`, `bump-build`, `bump-ver`) just to build; overwrite another person's work
  or let a test/session touch their profile or collection. The one exception is `asan-read`, on the folder they name:
  it [gives up the right to write there](docs/testing.md#the-long-asan-runs) before it starts.

## Before finishing

1. Code: build Debug and Release warning-free, lint, run isolated cases and audited static checks, then `.\dd.ps1 fmt`.
   Docs only: `pwsh -File tools/lint_repo.ps1`. Repeat ownership/thread tests under ASan.
2. In an isolated environment run `.\dd.ps1 test` and verify agent/native rendering for UI changes. For shared
   behavior use [ImageWalker 3.0's checks](../imagewalker/AGENTS.md#commands).
3. CI makes one Release build and test run on Windows x64 and Linux x64. Before a release, run locally what it does not:
   `.\dd.ps1 asan`, x86 (`python tools/dd.py build --config Release --arch x86`), Store
   (`python tools/dd.py build --winstore`), and the long ASan runs above.
4. Report commands, failures and untested platforms/configurations, including Linux, macOS, x86 and Store.

## Where to look

| Read | When |
| --- | --- |
| [Design](docs/design.md), [product](docs/product.md) | Model, index, thumbnails, threads, views, navigation and command behavior |
| [Collections](docs/collections.md), [locations](docs/locations.md), [faces](docs/faces.md) | Roots, duplicates, visits/maps, face book and face vectors |
| [Zoom](docs/zoom.md), [selection controls](docs/selection-controls.md), [rendering](docs/rendering.md) | Pan/navigator, selection panel, colour, HDR, subtitles and device loss |
| [File I/O](docs/file-io.md), [metadata](docs/metadata.md), [Movie](docs/movie.md) | Sidecars, rollback, tag mapping, edits and movie output |
| [Agent mode](docs/mcp.md), [crash reports](docs/crash.md) | MCP, `-tool:`, screenshots, recording, diagnostics and dumps |
| [Testing](docs/testing.md), [Linux](docs/linux.md), [dependencies](docs/third-party.md) | Fixtures, parity, packaging, platforms and exact verification commands |
| [Current release notes](docs/v-1.28.0.md) | Release-specific scope and evidence |
