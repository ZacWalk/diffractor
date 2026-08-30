---
description: Upgrade a fetched dependency without losing an integration constraint.
---

# Upgrade a dependency

Owning document: [third-party](../../docs/third-party.md).

Ask which dependency and which target version if not already stated.

1. **Never patch a fetched dependency.** Everything Diffractor owns about one is its pin in
   `cmake/dd-dependencies.json`, `cmake/vendored`, the CMake dependency and policy files, or the owned wrapper -
   [files.cpp](../../src/files.cpp) or a `files_*` decoder, [av_format.cpp](../../src/av_format.cpp),
   [metadata.cpp](../../src/metadata.cpp), [model_faces.cpp](../../src/model_faces.cpp),
   [util_spell.cpp](../../src/util_spell.cpp) or [util_zip.cpp](../../src/util_zip.cpp). A fix that seems to need
   the library's source belongs in the wrapper, the build configuration, or upstream: Diffractor keeps no fork.

2. **Inventory the integration constraints first.** List every constraint
   [third-party.md](../../docs/third-party.md) records for this dependency, why it exists, and the test that catches
   its loss. Several are invisible until one specific test fails - that is what an upgrade silently drops.

3. **Move the pin, regenerate, then re-apply.** Put the new archive's URL and SHA-256 in
   `cmake/dd-dependencies.json` - or in libfiles', libdesktop's or libmug's, for a library one of them fetches -
   and the new commit of libdesktop, libfiles, lib64 or libmug in its `cmake/Diffractor*.cmake` module. For FFmpeg,
   regenerate the Windows configuration in `cmake/vendored/ffmpeg-windows` for the new version;
   `tools/compare_ffmpeg_config.py`, which CI runs, compares it with Linux's. The guard is not "no divergence" but
   "no divergence that has not been accounted for": record any new platform switch beside the Windows
   configuration.

4. **Prove it through the wrapper, not the library**, whose own suite says nothing about Diffractor's integration.
   Build Debug with `.\dd.ps1 build debug`, then run `/test:*metadata*`, `/test:*video*`, `/test:*audio*`
   (`/test:*face*` for libmug), the format tests in [test_files.cpp](../../src/test_files.cpp) and any test the
   constraint inventory named, as `.\exe\diffractor64-d.exe /test:*metadata* | Out-Host`.

5. **Update the document**: the new version in [third-party.md](../../docs/third-party.md), with any constraint that
   changed shape, and any that is no longer needed because upstream took it.

6. **Full validation**, since a dependency change has no narrow blast radius: `.\dd.ps1 test` builds Debug and
   Release and runs every check in Release, and all but the suite in Debug.

Report: the version moved from and to, each constraint kept or retired, the tests run, and anything you could not
verify - an ARM64 or Linux path you did not build is worth saying out loud.
