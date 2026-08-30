---
description: Investigate a Diffractor crash report or dump and attribute the fault to a cause.
---

# Triage a crash

Owning document: [crash investigation](../../docs/crash.md); this prompt is the order to work in its numbered
sections, not a replacement for them.

Ask for the dump, report, or log if none was supplied.

1. **Read the report before the dump.** Version, build, backend and the open-file list - which
   `util_crash_files_db.h` records for the media files open when the process faulted - usually classify the fault.

2. **Symbolize** with the store setup in [crash.md](../../docs/crash.md#3-symbols). Do not guess at frames from
   names alone.

3. **Classify before fixing.** Which is it?
   - A **decode fault** on a specific file: the crash-guard skip list is the containing behavior, and the file
     should present as a failed item, not one still loading.
   - A **graphics fault**: check whether the hardware-acceleration fallback fired. If it did not, that is a second
     defect alongside the first.
   - A **startup fault** before the first window: the safe-start path owns this, and the user has no mental model
     for it. After two unsettled launches the next opens safe - the default layout, with GPU rendering and hardware
     decode off - and says so.
   - A **lifetime or currency fault**: a worker result applied to an object that moved on. Look for a
     `weak_ptr::lock()` with no accompanying generation, path or request check - lifetime is not currency - and for
     a handle whose lifetime was bound to visibility rather than existence.

4. **State the hypothesis as something falsifiable**, then find the discriminating check. Cap one hypothesis at
   three correction attempts, then stop and report.

5. **Record the invariant.** If the cause is a setting, a driver or a fallback that did not fire, write the
   invariant into the owning document, found through [AGENTS.md](../../AGENTS.md)'s ownership table, so the next
   reader does not re-derive it.

6. **Clean up.** Expanded images and PDBs are hundreds of megabytes and reproducible from the store: delete them
   from `tmp\`.

Report: the fault, the frame it was attributed to, the evidence for the attribution, whether a fix is proposed or
only a diagnosis, and which document you recorded the invariant in.
