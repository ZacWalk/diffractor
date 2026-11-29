---
description: Add a test to the Diffractor suite, in the right file, proven able to fail.
---

# Add a test

Owning document: [testing](../../docs/testing.md).

Ask the user which behavior to constrain if the conversation has not made it clear, then:

1. **Place it by subject, not by provenance**: in the file the [taxonomy](../../docs/testing.md#taxonomy) gives
   the code the test constrains. A regression goes there with the issue as a comment above its registration
   (`// Issue #177 - search term negation`); there is no regressions file.

2. **Check whether the behavior is reachable headless.** `view_state` runs without a window, through
   `browsing_fixture` in [test_fixtures.h](../../src/test_fixtures.h)
   ([testing](../../docs/testing.md#testing-behavior-without-a-window)). If the decision is trapped inside a method
   that also performs it, **extract the decision into a pure function** rather than building a window, as zoom,
   playback advance, the address-box session and the accelerator table are.

3. **Write it.** Assert the property, not a bound a systematic error could still satisfy, and keep the test within
   [what a test must not do](../../docs/testing.md#what-a-test-must-not-do): no ordering, wall-clock timing,
   machine fonts or DPI; no real dictionary, settings key or collection (use `test_temps`); no new files in
   `exe/test`, whose file count `expected_cached_item_count` and every search-count test assert - fixtures loaded
   by path go in `exe/test/excluded1`.

4. **Prove it can fail.** Break the behavior it targets, run the test, confirm it fails, restore, and report that
   you did. A test that cannot fail reports coverage that does not exist. Record a non-obvious negative case in a
   comment.

5. **Run the narrowest check**, then the lint; a filter matching nothing is a failure, not a silent pass:

   ```powershell
   .\dd.ps1 build debug
   .\exe\diffractor64-d.exe /test:*subject* | Out-Host
   pwsh -File tools/lint_repo.ps1
   ```

Report: which file the test went in and why, the assertion it makes, the negative case you confirmed, and the
check output.
