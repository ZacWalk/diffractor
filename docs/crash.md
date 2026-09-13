# Crash investigation

This document owns turning a Diffractor crash report into an attributed defect: what a report contains,
where symbols come from, how to make a minidump or a Linux report resolve, and how to tell the faulting frame
from the cause. What the code does belongs to [implementation.md](implementation.md) and the owning subject
document.

## 1. What a report contains

Nothing is sent from the process that crashes. libdesktop's crash reporter writes a report into the data folder,
and **the next start** sends it to diffractor.com (libdesktop's `platform::send_crash_reports`, to the
destination `df::crash_report_destination` in [app_crash_report.cpp](../src/app_crash_report.cpp) names) as a
`crash.zip` under the subject `Diffractor CRASH report`.
On Windows the reporter writes it from a thread of its own, with a minidump beside it, for an unhandled exception
and for what the C runtime ends the process for - `abort` and so `std::terminate`, an invalid parameter, a pure
virtual call - and then calls `app_frame::crash` ([app.cpp](../src/app.cpp)) there, which adds what the crashed
thread had open to the skip list, logs `*** CRASH ***` with the open files, the last file type opened and the
rendering function, and closes the log. On Linux its signal handler writes the report and the process ends with
its signal; nothing of Diffractor's runs. The `message` is what the crashed run told its report at startup
(`Release`, `Build`, `Version`, `Windows`, `Id`), then `Crash`, `Thread`, `Running`, `Build id`, `Reported: by the
start after the crash`, and `Open file <type> in <stage>` for each file open. The `diffractor` and `build` fields
name the release and build that crashed, not the one that sends, and say `unknown` for a crash before the run could
say. The zip holds:

- `Diffractor-<release>-<build>-<yyyymmdd>-<hhmmss>.crash.txt` (UTC) — the report.
- `Diffractor-<release>-<build>-<yyyymmdd>-<hhmmss>.dmp` — on Windows, a user minidump.
- `diffractor.log` — the crashing session, when the file the restart rotated to `diffractor.previous.log` is that
  session's: its last write falls between the run's start and its end. The session before it is not kept, since
  this start's log took the name, and a log a later run has written since is not sent as the crash's.

A Windows report is the Linux one's text ([section 8](#8-linux-reports)) without `-- status`, `-- maps` and
`-- backtrace`, which the minidump stands in for. Its `signal` is the exception code in hex with its name -
`SIGABRT` for abort, `STATUS_INVALID_CRUNTIME_PARAMETER`, `PURE_VIRTUAL_CALL` - and for an access violation `code`
is what the access was (1 a read, 2 a write, 3 an execute) and `address` where it was to. `build-id` is the PDB's
GUID and age, and `image-key` the executable's time stamp and size, as the symbol store keeps them
([section 3](#3-symbols)):

```
libdesktop crash report 1
application: Diffractor
executable: C:\Program Files\Diffractor\diffractor64.exe
system: Windows 10.0.26100 x64
build-id: 2381F095F87042C49FF900B4DD8CB65C1
image-key: 6B1D3B2F8eb000
signal: 0xc0000005 EXCEPTION_ACCESS_VIOLATION
code: 1 read
address: 0x0000000000000010
thread: 10540
thread-name: thumbnail_decode
pc: 0x00007ff79c39e38f
-- text 118
Release: 1.27.5
...
```

**Support** (`send_info`, [app_dialogs.cpp](../src/app_dialogs.cpp)) posts the same block and logs to the
same endpoint as `logs.zip` under `Diffractor LOG`, with no dump. Read the subject first: a `LOG` report is
a user asking for help, not a fault.

The minidump is the part most likely to be missing: the reporter writes the report first, and the minidump only
once it is safe, giving up on it - `dbghelp` missing, a lock the crashed thread holds - after twenty seconds; the
log then says `no minidump was written`. A report with no `.dmp` is therefore a real crash, not a truncated upload.
The report and the minidump stay in the data folder until they are sent or dropped; the zip is deleted once the
attempt ends.

libdesktop reports one crash: a thread that crashes while it is reported waits for it. Before anything else, and
whether or not it reports, `app_frame::crash` adds the files the crashed thread had open to the skip list
([crash-loop protection](implementation.md#crash-loop-protection)); the next start does too, from the report's
work, before anything scans (`app_frame::init`), for a report of its own release line. No report comes from the
Store build (`WINSTORE`), for which libdesktop writes none - its crashes reach Partner Center's health reports
through the `.appxsym` symbols in the upload `.\dd.ps1 store` builds, and `app_frame::crash` still keeps the skip
list - nor with `setting.send_crash_dumps` off, from a run with `-profile:`, or from an agent session without
`network` (`app_frame::apply_run_settings`), nor from the self-test (`/test`), whose crashes are the developer's to
see (`df::run_reports_to_diffractor`); Linux packages, Flatpak among them, report as any build does. When
Windows ends a hung or crashing process, in either build, its recovery callback (`save_recovery_state`) logs
`*** recover callback ***` and `Open file <type> in <stage>` for each open file, and adds them all to the skip list.

A start decides each report it finds (libdesktop's `platform::decide_crash_report_fate`), asking the settings of both
runs:

| Report | Fate |
|---|---|
| The run that crashed said `Reports: no` — a `-profile:` run, the self-test (`/test`), or a session without `network` | removed, unsent |
| This run has `-profile:`, or is a session without `network` | kept for a run that may send it |
| `Send crash reports` is off | removed, unsent |
| There is no network | kept |
| The server answers 2xx, or a 4xx other than 408 and 429 | sent, or refused: removed |
| The transfer fails, or the server answers 408, 429 or 5xx | kept, with every report not yet sent, and sent again at the next start |

The newest report goes first, so a server that takes only so many - diffractor.com takes ten in five minutes from
one address - takes the crash the user has just had. One instance deals with the reports at a time, so two started
together do not send one twice.

A report is sent from the web queue once the window is up, so a start that never makes one - an agent session with
no window - leaves it for the next. libdesktop keeps the sixteen newest, and the minidumps of the four newest, so a
crash at every start cannot fill the folder.

## 2. Read the logs before the dump

The log is cheaper than the dump and often decides the answer on its own. Each line holds the thread ID,
milliseconds since the first line, and its context - usually the function that logged it; paths show the
account name as `%user%`. Take:

- **Lines 1-2** — version, build, OS, bit-ness, `debug`/`release`, core count.
- **Startup block** — settings backend, GPU adapter and vendor/device IDs, its driver version, whether the
  D3D11 device was created, `p010`/`nv12` support, image budgets.
- **Timeline** — compare the last line's time with `Process Uptime` in the dump: a long gap means the
  fault has no logged neighbour and the log is only context.
- **The tail** — `Add file type to crash list <type>` and `Open file <type> in <stage>` for each open file, the
  crashed thread's marked `(faulting thread)`, then `*** CRASH ***`, plus `Last file type opened` and `Rendering
  function` (from `render::rendering_func`, maintained by `render::scope_rendering_func`) when they were set. The
  reporter's thread writes them once the report is safe, so a crash that holds the log's lock has none.
- **`skipping <n> file(s) that crashed a previous run of this release`** — files earlier crashes listed,
  left unscanned in this session.
- **The previous log** — if it shows the same anomaly, the crash is reproducible on that machine and the
  anomaly is a lead rather than a coincidence.
- **`perf results`** — what a run that ended normally cost, as one table: Diffractor's own areas, and painting,
  Direct3D and the software renderer in the rows libdesktop gives (`render::counter_rows`), whose own lines at the
  end Diffractor turns off so each fact is logged once.

A log that reaches 4 MiB says `*** log truncated ...` and then keeps only `main` and `perf` lines, so its
crash tail is missing. Anything a `__try`/`__except` or `catch` swallowed appears here and nowhere else; a
swallowed fault minutes before the crash is a suspect, not a footnote.

A Linux log has no such tail, for the crashing process cannot log from its handler and the file's own buffer is
lost with it. The report's `-- log` section, on both systems, holds the last 16 KiB the log was given, lines the
file never got included, and the `Open file` lines are in the message and the report's work. The start that sends
the report logs what it found - `<n> crash report(s) were left by earlier runs, and <m> file(s) they had open are
skipped`, then `Add file type to crash list <type>` for each - and what became of each (`crash report <name> was
sent (200)`, `is kept for a run that can send it`, `is not sent: ...`).

## 3. Symbols

On Linux a report is a text file and its addresses resolve against the binary's debug information, which a
release build has none of: see [section 8](#8-linux-reports). What follows is Windows'.

[tools/diffractor.ps1](../tools/diffractor.ps1)'s `Add-ToSymbolStore` publishes with
`symstore add /r /f <file> /s c:\code\symbols /t Diffractor /compress`, run from the Windows SDK's
`Windows Kits\10\Debuggers\x64`: its **Debugging Tools for Windows**, without which desktop and Store
packaging fail before changing the version (`Get-SymStore`). Without administrator rights, deploy an SDK
administrative image under `%LOCALAPPDATA%\Microsoft\WindowsSDK\Debuggers\<SDK version>`, keeping that
layout; the newest version is used when there is no machine-installed copy. The 32- and 64-bit desktop
binaries and the Store `diffractor.exe` are published with their PDBs, so:

- The store is `c:\code\symbols`, indexed by `<name>\<key>\<name>.ex_` / `.pd_`.
- Entries are **cab-compressed**, so they must be `expand`ed before a debugger can use them as an image.

The console debugger is the WinDbg store app, not the Windows Kits install:

```powershell
$cdb = Join-Path (Get-AppxPackage *WinDbg*).InstallLocation 'amd64\cdb.exe'
```

## 4. The minidump trap

A user minidump does not contain the executable's PE header. `dbghelp` therefore
cannot read the debug directory, cannot find the PDB, and reports
`Image header paged out` / `(no symbols)`. A symbol path alone — `-y srv*...` — is not
enough, and pointing `-i` at the symbol server does not help either.

The image has to be on disk, uncompressed, and matched:

```powershell
<# Step 1: module range end minus start gives the image size. #>
& $cdb -z <dump> -c "lm m diffractor*; q"

<# Step 2: store keys are TimeDateStamp plus size; filter by the size suffix. #>
Get-ChildItem c:\code\symbols\diffractor64.exe | Where-Object Name -like '*30a3000'

<# Step 3: expand the image and PDB side by side. #>
expand c:\code\symbols\diffractor64.exe\<key>\diffractor64.ex_ tmp\bin\diffractor64.exe
expand c:\code\symbols\diffractor64.pdb\<guid+age>\diffractor64.pd_ tmp\bin\diffractor64.pdb

<# Step 4: -i supplies the image and -y supplies symbols. #>
& $cdb -z <dump> `
  -y "<checkout>\tmp\bin;srv*c:\code\symbols*https://msdl.microsoft.com/download/symbols" `
  -i "<checkout>\tmp\bin" `
  -c ".lines -e; .reload /f; .ecxr; kv; q"
```

**Several store entries share one size suffix** — one per build that day. Pick by the
leading `TimeDateStamp`, or try each: the wrong image says `image header does not
match memory image header` and then `mismatched pdb`. The matching PDB key is the one
whose folder timestamp is minutes after the image's; `lmvm diffractor64` prints the
image `Timestamp:` once the right one loads, which confirms the pair.

Run cdb from a `.ps1` invoked as `pwsh -NoProfile -File`. An inline
`pwsh -Command "...$var..."` loses its variables to the outer shell.

## 5. Local debug builds

A crash you can reproduce is quickest to read live. `.\dd.ps1 vs` builds Debug x64 and opens
`exe\diffractor64-d.exe` in the Visual Studio debugger; F5 starts it, and the crash stops at the
faulting line with the Call Stack window (Ctrl+Alt+C) showing how it got there. `--config Release`
debugs the Release build instead, `--no-build true` skips the build, `--dry-run` prints what it would
do, and `--open <path>` hands Diffractor a file or folder. Run directly, as
`pwsh -File tools/diffractor.ps1 vs`, it takes `--no-build` alone and passes any other argument to
Diffractor.

A dump from `exe\diffractor64-d.exe` usually has no stored symbols, and the local PDB
has been relinked since. Force the mismatched PDB on:

```
.reload /f /i diffractor64-d.exe=<base>,<size>
```

The result is approximate: treat function names as a strong hint and line numbers as weaker evidence.
Verify the answer against current source before acting on it.

## 6. Reading the fault

In order, and stopping as soon as the answer is unambiguous:

- `.ecxr` — switch to the stored exception context. Everything else is meaningless
  without it. Read the faulting instruction and the register it dereferenced; `rax=0`
  with `mov rax,[rax]` is a null virtual call, `0xcccccccc` is uninitialised debug
  memory, a plausible-looking-but-wrong pointer is a lifetime or corruption bug.
- `kv` — the stack. Frames below an unresolved module are unreliable, because x64
  unwinding needs that module's unwind info.
- `!analyze -v` — the bucket, `Failure.Exception.Code`, and `Timeline.Process.Start.DeltaSec`.
- `dps <rsp> <stack-top>` — a raw scan of the stack region. When `kv` dies at a
  system DLL this recovers the app frames above it, which is usually what identifies
  the feature involved.
- `~*k` — the other threads, to see what work was in flight.
- `?? setting.<field>` — globals read straight out of the dump. The fastest way to
  confirm which configuration produced the crash.

## 7. Attribution

**The faulting frame is not always the culprit.** Two cases recur:

- **Heap corruption** (`!analyze` bucket `HEAP_CORRUPTION`, original exception
  `0xC0000374`). The fault is in `RtlpFreeHeapInternal` on some innocent free, often
  inside a system DLL. The corrupter ran earlier and left no frame. Go back to the log
  and look for a swallowed fault, a third-party or driver call, or an operation that
  writes a buffer — and check whether the previous session shows the same thing.
- **Deliberate crashes.** A Debug build's `debug_action` tool ([mcp](mcp.md)) crashes on purpose:
  `crash` writes through a null pointer in `app_frame::run_test_action`, and `send-crash-report` sends a
  report whose "dump" is the fixture `Test.jpg`. A crash with `run_console_tests` on its stack and an
  uptime of seconds is a `/test` console run, not a user session. `run_test_action` is compiled under MSVC's
  `_DEBUG`, which GCC never defines, so a Linux build has neither; to see the Linux path, signal the process:
  `kill -SEGV <pid>` writes a report whose code is `SI_USER` and whose thread is the one the kernel chose, and
  `tgkill` names a thread. A Linux `/test` run installs the reporter like any other, so its crash leaves a
  report for the next start.

An attributed crash needs three things that agree: the faulting instruction, a
mechanism in our code that produces it, and something in the log or the dump's globals
that says this configuration took that path. Two out of three is a hypothesis.

## 8. Linux reports

libdesktop's handler for SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT and SIGSYS writes one text file per crash into
the application's data folder - `$XDG_DATA_HOME/diffractor`, which is `~/.local/share/diffractor`, or
`~/.var/app/<id>/data/diffractor` in a Flatpak - as `diffractor-crash-<yyyymmdd>-<hhmmss>-<process>.txt` (UTC). It
is written as `.part` and renamed once whole, and the handler then lets the signal end the process, so the exit
status and any core dump are the system's. Only calls a signal handler may make are used in it, on a stack of its
own, so a stack overflow is reported too; a report that takes ten seconds is given up, and the signal ends the
process anyway.

```
libdesktop crash report 1
application: Diffractor
executable: /app/bin/diffractor
build-id: 8c7d00112233445566778899aabbccddeeff0011
load-base: 0x55d0c0000000
signal: 11 SIGSEGV
code: 1 SEGV_MAPERR
address: 0x0000000000000008
thread: 4243
thread-name: thumbnail_decod
pc: 0x000055d0c1e0a5c0
-- text 118
Release: 1.27.5
...
```

The header says what ended the process and where, and `-- text` what Diffractor told its report at startup
(`df::crash_report_text`: release, build, whether the run reports, and the lines the logo's tooltip starts with),
set again once the command line says whether the run reports. The rest are sections:

| Section | Holds |
|---|---|
| `-- work` | One per file a worker had open, with the thread that had it and the stage: `crash_files_db` keeps the list where the handler reads it without a lock. These paths stay on the machine |
| `-- backtrace` | The faulting thread's frames, as `<module>(<symbol>+<offset>)[<address>]`: the first are the handler's own, up to libc's signal trampoline (`libc.so.6(+0x...)`), and the frame after it is where the fault was |
| `-- log` | The last 16 KiB the log was given, whether or not its file kept them |
| `-- status` | `/proc/self/status`: `VmRSS` and `VmPeak` say whether the process ran out of memory |
| `-- maps` | `/proc/self/maps`: what was mapped where, which with `load-base` turns an address into an offset in a binary |

What is sent is the report without its work, with only programs and libraries named in the memory map (a decoder's
mapped photo is the user's), and with the account name in a path replaced by `%user%`, as the log does. The files
that were open go in the message by type and stage, as the log lists them.

**Symbolizing.** A Release build from source is compiled without `-g`, so its report resolves to function names
from the binary's symbol table, and to lines only against debug information of the same build; the Flatpak is
compiled with `-g`, and keeps that information apart, in its `.Debug` extension:

1. Find the binary by `build-id`: `readelf -n diffractor | grep 'Build ID'`. A rebuild of the same commit has
   another one - the build date is in the binary - so keep the debug file of every build that ships. A Flatpak's
   is in its `.Debug` extension, which the bundle leaves out and the repository it was built in keeps
   ([packaging](../packaging/flatpak/README.md)), as `lib/diffractor/diffractor.debug`; its build id is the
   binary's.
2. `pc` less `load-base` is where the fault is in the binary; a frame's `(+0x<offset>)` is already relative, and a
   frame with only `[<address>]` less `load-base` is. A caller's address is where the call returns to, so one less
   points into the call:

   ```bash
   addr2line -f -C -i -p -e diffractor.debug 0x1e0a5c0   # pc - load-base: the faulting instruction
   addr2line -f -C -i -p -e diffractor.debug 0x1e0a41f   # a caller: its offset - 1
   eu-addr2line -f -C -i -e diffractor 0x1e0a41f --debuginfo-path=<folder of .build-id>
   ```

3. A frame in a library - `libc.so.6(+0x...)` - is resolved against that library's own debug information, which
   the distribution ships as a `-dbgsym` package. When `load-base` is not at hand, the executable's first line in
   `-- maps` (offset `00000000`) is it.

Read the `thread-name` first: a worker named for its queue (`thumbnail_decod`, `scan_folder`) names the stage that
faulted, and the `Open file` lines say which type of file it had open. The faulting frame is no more the culprit
here than on Windows ([section 7](#7-attribution)).

## Where this lives

| Crash-handling subject | Source |
|---|---|
| What the crashing process keeps of a crash | `app_frame::crash` in [app.cpp](../src/app.cpp); `send_info` and `calc_app_info` in [app_dialogs.cpp](../src/app_dialogs.cpp) and [app.cpp](../src/app.cpp) for Support's report |
| A Windows report: the exception filter and the C runtime's fatal paths, the reporter's thread, the report and minidump it writes, and the stack a thread keeps | libdesktop's [win/crash.cpp](https://github.com/ZacWalk/libdesktop/blob/main/src/platform/win/crash.cpp) |
| Restart and recovery registration | libdesktop's [process.cpp](https://github.com/ZacWalk/libdesktop/blob/main/src/platform/win/process.cpp) |
| A Linux report: the signal handler, the file, and the stacks it runs on | libdesktop's [posix/crash.cpp](https://github.com/ZacWalk/libdesktop/blob/main/src/platform/posix/crash.cpp) and [linux/crash.cpp](https://github.com/ZacWalk/libdesktop/blob/main/src/platform/linux/crash.cpp) |
| The text and work a report keeps, and finding, reading, tidying and removing reports | libdesktop's [crash_reports.cpp](https://github.com/ZacWalk/libdesktop/blob/main/src/platform/crash_reports.cpp) and [crash.h](https://github.com/ZacWalk/libdesktop/blob/main/include/libdesktop/platform/crash.h) |
| What a run tells its report, and what the next start does with one: skip list, send, drop or keep | [app_crash_report.cpp](../src/app_crash_report.cpp), called from `app_frame::pre_init`, `parse_command_line` and `init`, and `check_for_updates_and_location` in [app.cpp](../src/app.cpp) |
| A report's message, its zip and the post, and which reports are sent, dropped or kept | libdesktop's [crash_send.cpp](https://github.com/ZacWalk/libdesktop/blob/main/src/platform/crash_send.cpp) and [crash_send.h](https://github.com/ZacWalk/libdesktop/blob/main/include/libdesktop/platform/crash_send.h); the zip's compressor is `df::deflate_raw` in [util_zip.cpp](../src/util_zip.cpp) |
| The open-file list a fault records, and its bounds | [util_crash_files_db.h](../src/util_crash_files_db.h); `app_frame::save_recovery_state` in [app.cpp](../src/app.cpp) |
| The graphics crash guard and hardware-acceleration fallback | libdesktop's [settings.cpp](https://github.com/ZacWalk/libdesktop/blob/main/src/platform/win/settings.cpp) keeps the guards; `apply_gpu_crash_guard` in [app.cpp](../src/app.cpp) falls back from them |
| The safe start after two unsettled launches | `app_frame::load_settings` in [app.cpp](../src/app.cpp), `decide_startup` in [app_settings.h](../src/app_settings.h), `reset_presentation` in [app_settings.cpp](../src/app_settings.cpp) |
| Diagnostic log and session counters | libdesktop's [core/log.h](https://github.com/ZacWalk/libdesktop/blob/main/include/libdesktop/core/log.h), [core/util.h](https://github.com/ZacWalk/libdesktop/blob/main/include/libdesktop/core/util.h), [platform/app.h](https://github.com/ZacWalk/libdesktop/blob/main/include/libdesktop/platform/app.h) and [render/counters.h](https://github.com/ZacWalk/libdesktop/blob/main/include/libdesktop/render/counters.h); `df::log_perf_summary` in [app_perf.cpp](../src/app_perf.cpp) and [app_perf.h](../src/app_perf.h) |
| SDK symbol-store discovery and publishing | `Get-SymStore` and `Add-ToSymbolStore` in [tools/diffractor.ps1](../tools/diffractor.ps1), checked by [test_release_tools.ps1](../tools/test_release_tools.ps1) |
| Debugging a reproducible crash in Visual Studio (`.\dd.ps1 vs`) | `Open-VisualStudio` in [tools/diffractor.ps1](../tools/diffractor.ps1) |
| Deliberate crashes in a Debug build | `app_frame::run_test_action` in [app_commands.cpp](../src/app_commands.cpp) |
