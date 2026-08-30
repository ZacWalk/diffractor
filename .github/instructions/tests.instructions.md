---
description: Where a test belongs, what the runner enforces, and what a test may not do.
applyTo: 'src/test_*.cpp, src/test_*.h, src/test.h'
---

# Tests

Owning document: [testing](../../docs/testing.md); read its [taxonomy](../../docs/testing.md#taxonomy) before
adding a file.

## Placement

Ask what the test **constrains**, not what prompted it.

- A regression goes in the file that owns the behavior, with the issue as a comment above its registration:
  `// Issue #177 - search term negation`. There is no regressions file: organised by provenance, a
  subject-scoped run silently misses coverage.
- A test needing two subjects belongs to the one whose contract it would falsify.
- A helper used in one file stays `static` there; used from two, it moves to `test_fixtures.h` as `inline`.

## The runner enforces

A test that asserts nothing, a duplicate test name, and a filter matching no test each **fail**
([testing](../../docs/testing.md#what-the-runner-enforces)).

Release-only decoder fuzz sweeps and the closest-location lookup are guarded by `#ifndef _DEBUG`; keep that
conditional coverage aligned between configurations so a missing registration is visible.

## A test must not

[Testing](../../docs/testing.md#what-a-test-must-not-do) says why:

- **Persist user state** - a real dictionary, settings key or collection. Use `test_temps`.
- **Depend on another test.** Only `shared_test_context`, the loaded index and gazetteer, carries between tests.
- **Depend on ordering, wall-clock timing, or the machine's fonts and DPI.** Layout tests measure through a stub
  measure context.
- **Add files to `exe/test`**, whose file count `expected_cached_item_count` and every search-count test assert.
  Fixtures loaded by path go in `exe/test/excluded1`.

## Prove it can fail

A test that cannot fail reports coverage that does not exist. Break the behavior, confirm the test fails, restore,
and record a non-obvious negative case in a comment. Assert the property, not a bound a systematic error could still
satisfy: an unbiased residual catches truncation a tolerance check cannot.

A test driving the completion strategy runs its pass on a real worker thread: `index_state::auto_complete_words`
asserts it is not on the UI thread, and `run_completion_worker` models the hop with a `deferred_async_strategy`;
running it inline trips the assertion.

## Checks

Narrow first: `.\dd.ps1 build debug`, then `.\exe\diffractor64-d.exe /test:*subject* | Out-Host`.
`.\dd.ps1 test --label headless` runs the lint, the translation checks and the agent session in both builds, and
the suite in Release.
