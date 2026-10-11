# Crash investigation

This document owns turning a Diffractor crash report into an attributed defect: what a report contains, where symbols
come from, how to make a minidump or a Linux report resolve, and how to tell the faulting frame from the cause. Why a
file that crashed a run is skipped by the next is [design.md](design.md#crash-loop-protection); libdesktop's reporter is
in its [sys.md](../../libdesktop/docs/sys.md), and the sending in its [web.md](../../libdesktop/docs/web.md).

## 1. What a report contains

Nothing is sent from the process that crashes. `df_app_config` in [app.c](../src/app.c) asks libdesktop for its crash
reporter (`pf_config.crash_reports`), which writes a report into the data folder, and **the next start** sends it to
diffractor.com. Three kinds of run leave no report:

- The test program (`diffractor64-tests`, `diffractor-tests` on Linux) asks for no reporter: its crashes are the
  developer's to see.
- An agent session (`-mcp`, `-tool:`) is given none by libdesktop, and reads no reports either.
- The Store build's reporter writes nothing (`pf_config.crash_notify_only`): it only tells the application. Its crashes
  reach Partner Center's health reports through the `.appxsym` symbols `.\dd.ps1 store` puts in the upload.

Linux packages, the Flatpak among them, report as any build does.

One kind of crash leaves no report in any run: a Windows `__fastfail`, which no handler in the process sees. A call
Control Flow Guard refuses ends this way ([section 6](#6-reading-the-fault)). Windows Error Reporting still records it
in the Application event log, and writes a dump where the machine is set to keep them.

On Windows a thread of the reporter's own, started when it is installed, writes the report and then a minidump beside it
through the system's `dbghelp.dll`. It does so for an unhandled exception and for what the C runtime ends the process
for: `abort`, an invalid parameter, a pure virtual call. The crashed thread waits for it twenty seconds at most, and the
process then ends as it would have: an unhandled exception goes on to Windows Error Reporting. Where the reporter's
thread could not be started, the crashed thread writes the report itself, and the application is not told. On Linux the
signal handler wakes the reporter's thread ([section 8](#8-linux-reports)). One crash is reported: a thread that crashes
while another's is reported waits for it.

The reporter's thread then calls `df_on_crash` in [app.c](../src/app.c) while the crashed thread waits; the Store
build's reporter calls it too. It adds the files the crashed thread had open to the skip list - every file a worker had
open, when the crashed thread had none - `diffractor-files-that-crash.txt` in the data folder
([crash-loop protection](design.md#crash-loop-protection)), and logs `Open file <type> in <stage>` for each file a
worker had open, `*** CRASH ***`, and `Last file type opened: <type>`. It waits for no lock longer than half a second,
since the crashed thread may hold it, and logs `open files busy` when it gives up. A process Windows ends for hanging is
not a crash: it leaves no report and adds nothing to the skip list.

A report is text. Its header says which build crashed, and what ended it where:

```
libdesktop crash report 1
application: Diffractor
executable: C:\Program Files\Diffractor\diffractor64.exe
system: Windows 10.0.26100 x64
build-id: 2381F095F87042C49FF900B4DD8CB65C1
image-key: 6B1D3B2F30a3000
load-base: 0x7ff79a1e0000
started: 1767225600
process: 10236
time: 1767225914
uptime: 314
signal: 0xc0000005 EXCEPTION_ACCESS_VIOLATION
code: 1 read
address: 0x0000000000000010
thread: 10540
thread-name: media decode_video
pc: 0x00007ff79c39e38f
sp: 0x000000c4a1bfe5a0
-- text 162
Release: 1.27.5
...
```

- `build-id` is the PDB's GUID and age, and `image-key` the executable's time stamp and image size: the keys the symbol
  store files them under ([section 3](#3-symbols)).
- `started` and `time` are Unix seconds, and `uptime` the seconds between them.
- `signal` is the exception code with its name: `SIGABRT` for abort, `STATUS_INVALID_CRUNTIME_PARAMETER`,
  `PURE_VIRTUAL_CALL`, `STATUS_HEAP_CORRUPTION`, or an `EXCEPTION_` name.
- `code` and `address` come with an access violation or an in-page error alone: `code` is what the access was (1 a read,
  2 a write, 3 an execute) and `address` where it was to. An in-page error adds `io-status`, why the page could not be
  read.
- `thread-name` is there when the thread has a name, and `check` names the invariant and its line when an `ld_trap`
  check broke.

The sections follow. `-- text` is what Diffractor told its report at startup (`df_crash_report_text` in
[app_crash_report.c](../src/app_crash_report.c)): `Release`, `Build`, `Reports: yes` or `no` for whether the run may
send reports, `Version`, the system with its bit-ness and `debug` or `release` - on a line headed `Windows:`, on Linux
too - and `Id`, a CRC-32C of the account name. The text is set once the version is known, and again once the command
line has said whether the run may use the network. Each `-- work` is a file a worker had open, with its stage and its
path; these paths stay on the machine. `-- log` is the last 16 KiB the log was given, and `-- end` ends a report that
was written whole.

A start of the window reads the reports earlier runs left, before anything scans, and `df_collect_crash_reports` in
[app_crash_report.c](../src/app_crash_report.c) adds the files they had open to the skip list: those the faulting thread
had, or every one when it had none, for a report of this release line. Once the window is up a queue of their own, so
a slow upload holds up nothing else, sends them (`df_send_collected_crash_reports`, through libdesktop's
`web_crash_send`), the newest first, so the crash the user has just had goes before older ones. Closing the window stops
a send, and the reports not yet sent are kept for the next start. One instance deals with the reports at a time, so two started together do not send one
twice. Installing the reporter keeps the sixteen newest reports, and the minidumps of the four newest, so a crash at
every start cannot fill the folder.

libdesktop's `web_crash_decide` decides each report, asking the settings of both runs, in this order:

| Report | Fate |
|---|---|
| The run that crashed said `Reports: no`: it had `-profile:` or `-test` | removed, unsent |
| This run may not report (`df_run_reports_to_diffractor`): it has `-profile:` | kept for a run that may |
| Options' crash-report setting (`send_crash_dumps`) is off | removed, unsent |
| There is no network | kept |
| The server answers 2xx | sent: removed |
| The server answers anything else below 500 but 408 and 429 | refused: removed |
| Nothing reaches the server, or it answers 408, 429, or 500 and above | kept, with every report after it, for the next start |

A report is posted to diffractor.com's `/crash` under the subject `Diffractor CRASH report`. Its `diffractor` and
`build` fields name the release and build that crashed, not the one that sends, and say `unknown` for a crash before the
run could say. Its message is the report's `-- text`, then `Crash: <signal> (<code>) at <address>`, `Thread`,
`Running: <n> seconds`, `Build id`, `Reported: by the start after the crash`, and `Open file <type> in <stage>` for each
file a worker had open, the faulting thread's marked `(faulting thread)`. Its file is a `crash.zip`, made in memory:

- `Diffractor-<release>-<build>-<yyyymmdd>-<hhmmss>.crash.txt`, stamped with the time of the crash (UTC): the report as
  it is shared, without its work or log tail and with the account name in a path replaced by `%user%`.
- `Diffractor-<release>-<build>-<yyyymmdd>-<hhmmss>.dmp`: on Windows, the minidump, left out when it would make the zip
  larger than 10 MiB.

The current log records upload outcomes under `crash reports` and startup read failures under `reading crash reports`.
The crashed run's log is not sent: Diffractor's destination (`df_crash_report_destination`) names no log to send. When a
crash needs its log, a Support report sent from the start after it carries the crashed run's as
`diffractor.previous.log`.

The minidump is the part most likely to be missing, for the reporter writes the report first. Without `dbghelp.dll`, or
when the dump fails, `df_on_crash` logs `no minidump was written`; a dump still unwritten when the crashed thread stops
waiting is lost with the process, and so is the log's crash tail. A report with no `.dmp` is therefore a real crash, not
a truncated upload. The report and its minidump stay in the data folder until they are sent or removed.

**Support** (`df_send_info` in [app_dialogs.c](../src/app_dialogs.c)) posts to the same endpoint under the subject
`Diffractor LOG`, where the network is allowed: its message is the version, system, memory use and index state
`df_frame_calc_app_info` in [app.c](../src/app.c) gives, and its file a `logs.zip` holding `diffractor.log` and
`diffractor.previous.log`, with no report and no dump. Its dialog can cancel the send. Read the subject first: a `LOG` report is a user asking for help,
not a fault.

## 2. Read the logs before the dump

The log is cheaper than the dump and often decides the answer on its own. `diffractor.log` is in the data folder, and
the run before it is `diffractor.previous.log`. Each line holds the thread ID, milliseconds since the first line, and
its context - usually the function that logged it - and paths show the account name as `%user%`. Each line is written to
the file as it is logged, so a crash loses none of them. Take:

- **The start**: Diffractor's version, then the system, its bit-ness, `debug` or `release`, and the core count;
  libdesktop's line saying where crash reports are written, or why there are none; and how the window draws -
  `GPU rendering: <adapter>`, or why the CPU draws. A start after the graphics or hardware video decoding ended a run
  says so: `Previous run lost the GPU device - using software rendering for this recovery session`, or
  `Previous run crashed during hardware video decode - disabling HW video decode (GPU rendering kept)`. After two starts
  that did not settle, `<n> starts did not settle - reverting to safe presentation`.
- **The timeline**: compare the last line's time with the report's `uptime`. A long gap means the fault has no logged
  neighbour, and the log is only context.
- **The tail**: `Add file type to crash list <type>` for each file added to the skip list, and
  `Open file <type> in <stage>` for each file open, the crashed thread's marked `(faulting thread)`, then
  `*** CRASH ***` and `Last file type opened: <type>`. `df_on_crash` writes them on the reporter's thread once the
  report is written, so a crash whose report was not finished in time has none.
- **`skipping <n> file(s) that crashed a previous run of this release`**: what the skip list holds, left unscanned in
  this session; it ends `- the crash list is full` when the list can take no more.
- **`<n> crash report(s) were left by earlier runs, and <m> file(s) they had open are skipped`**: the reports this start
  found, with `Add file type to crash list <type>` for each file it added.
- **The previous log**: if it shows the same anomaly, the crash is reproducible on that machine, and the anomaly is a
  lead rather than a coincidence.
- **`perf results`**: what a run that ended normally cost, as one table headed `### Diffractor performance results`
  (`df_log_perf_summary` in [app_perf.c](../src/app_perf.c)): the runs, total, average and maximum of each operation, by
  area. Its Memory rows are what the application held as it began to close: the working set, the commit, the heap, and
  the heap by consumer - live bytes under Total, the peak under Maximum, and live blocks under Runs. Interned strings
  and the search index are measured, not counted, so they have no peak. Other is the heap no consumer is tagged with.

A log that reaches 4 MiB says `*** log truncated at <n> bytes - only end-of-session summaries follow ***`, and then
keeps only the lines whose context is `main` or begins `perf`, so its crash tail is missing. The local report's
`-- log` is written before `df_on_crash` runs, so the handler's own messages are in the log file alone.

## 3. Symbols

On Linux a report resolves against the binary's own symbols and debug information: see [section 8](#8-linux-reports).
What follows is Windows'.

[tools/diffractor.ps1](../tools/diffractor.ps1)'s `Add-ToSymbolStore` publishes each binary and its PDB with
`symstore add /r /f <file> /s c:\code\symbols /t Diffractor /compress`. `Get-SymStore` finds `symstore.exe` in the
Windows SDK's **Debugging Tools for Windows**, `Debuggers\x64` beside the installed SDK, and desktop and Store packaging
stop without it before changing the version. Without administrator rights, deploy an SDK administrative image under
`%LOCALAPPDATA%\Microsoft\WindowsSDK\Debuggers\<SDK version>`, keeping its `Windows Kits\10\Debuggers\x64` layout; the
newest version is used where there is no installed copy. `.\dd.ps1 desktop` publishes `diffractor32.exe` and
`diffractor64.exe` with their PDBs, and `.\dd.ps1 store` the Store's `diffractor.exe`, so:

- The store is `c:\code\symbols`, which files an image as `<name>.exe\<image-key>\<name>.ex_` and a PDB as
  `<name>.pdb\<build-id>\<name>.pd_`.
- Entries are **cab-compressed**, so they must be `expand`ed before a debugger can use them as an image.

The console debugger is the WinDbg store app, not the Windows Kits install:

```powershell
$cdb = Join-Path (Get-AppxPackage *WinDbg*).InstallLocation 'amd64\cdb.exe'
```

## 4. The minidump trap

A user minidump does not contain the executable's PE header. `dbghelp` therefore cannot read the debug directory, cannot
find the PDB, and reports `Image header paged out` / `(no symbols)`. A symbol path alone - `-y srv*...` - is not enough,
and pointing `-i` at the symbol server does not help either.

The image has to be on disk, uncompressed, and matched. The report's `image-key` and `build-id` are the store's keys:

```powershell
<# Step 1: expand the image and PDB side by side. #>
expand c:\code\symbols\diffractor64.exe\<image-key>\diffractor64.ex_ tmp\bin\diffractor64.exe
expand c:\code\symbols\diffractor64.pdb\<build-id>\diffractor64.pd_ tmp\bin\diffractor64.pdb

<# Step 2: -i supplies the image and -y supplies symbols. #>
& $cdb -z <dump> `
  -y "<checkout>\tmp\bin;srv*c:\code\symbols*https://msdl.microsoft.com/download/symbols" `
  -i "<checkout>\tmp\bin" `
  -c ".lines -e; .reload /f; .ecxr; kv; q"
```

A dump without its report gives the image's size, and the store's image key is the time stamp then the size:

```powershell
<# The module range, end minus start, is the image size. #>
& $cdb -z <dump> -c "lm m diffractor*; q"

<# Filter the store's keys by the size suffix. #>
Get-ChildItem c:\code\symbols\diffractor64.exe | Where-Object Name -like '*30a3000'
```

**Several store entries share one size suffix** - one per build that day. Pick by the leading time stamp, or try each:
the wrong image says `image header does not match memory image header` and then `mismatched pdb`. The matching PDB key
is the one whose folder time is minutes after the image's; `lmvm diffractor64` prints the image's `Timestamp:` once the
right one loads, which confirms the pair.

Run cdb from a `.ps1` invoked as `pwsh -NoProfile -File`. An inline `pwsh -Command "...$var..."` loses its variables to
the outer shell.

## 5. Local debug builds

A crash you can reproduce is quickest to read live. `.\dd.ps1 vs-debug` builds Debug x64 and opens `exe\diffractor64-d.exe`
under the Visual Studio debugger (`devenv /debugexe`); F5 starts it, and a crash stops at the faulting line with the
Call Stack window (Ctrl+Alt+C) showing how it got there. `--config Release` debugs the Release build instead,
`--no-build` skips the build, `--dry-run` prints what it would do, and any other argument - a folder to open - goes to
Diffractor. It needs Visual Studio itself: Build Tools alone cannot debug.

A dump from `exe\diffractor64-d.exe` usually has no stored symbols, and the local PDB has been relinked since. Force the
mismatched PDB on:

```
.reload /f /i diffractor64-d.exe=<base>,<size>
```

The result is approximate: treat function names as a strong hint and line numbers as weaker evidence. Verify the answer
against current source before acting on it.

## 6. Reading the fault

In order, and stopping as soon as the answer is unambiguous:

- `.ecxr` - switch to the stored exception context. Everything else is meaningless without it. Read the faulting
  instruction and the register it dereferenced: `rax=0` with `call qword ptr [rax+...]` is a call through a null table
  of functions, `0xcccccccc` is uninitialised debug memory, and a plausible-looking but wrong pointer is a lifetime or
  corruption bug.
- `0xc0000409` with first parameter `0xa` - Control Flow Guard refused an indirect call. Look up the address called with
  `ln`: if it is not the start of a function, the pointer was corrupted; if it is, the program's guard table omits it,
  which is a build fault. `python tools/check_cfg_targets.py <program>` lists what an x64 program's table omits.
- `kv` - the stack. Frames below an unresolved module are unreliable, because x64 unwinding needs that module's unwind
  info.
- `!analyze -v` - the bucket, `Failure.Exception.Code`, and `Timeline.Process.Start.DeltaSec`.
- `dps <rsp> <stack-top>` - a raw scan of the stack region. When `kv` dies at a system DLL this recovers the
  application's frames above it, which is usually what identifies the feature involved.
- `~*k` - the other threads, to see what work was in flight.
- `?? diffractor64!settings.<field>` - the settings `df_setting()` returns, read straight out of the dump: the fastest
  way to confirm which configuration produced the crash.

## 7. Attribution

**The faulting frame is not always the culprit.** Two cases recur:

- **Heap corruption** (`!analyze` bucket `HEAP_CORRUPTION`, original exception `0xC0000374`, which a report names
  `STATUS_HEAP_CORRUPTION`). The fault is in `RtlpFreeHeapInternal` on some innocent free, often inside a system DLL.
  The corrupter ran earlier and left no frame. Go back to the log and look for a third-party or driver call, or an
  operation that writes a buffer - and check whether the previous session shows the same thing.
- **Deliberate crashes.** A Debug build's `debug_action` tool ([mcp](mcp.md)) crashes on purpose through
  `df_frame_run_test_action` in [app.c](../src/app.c): `crash` writes through a null pointer, and `send-crash-report`
  sends a report made on the spot, `signal: 0 TEST`, whose "dump" is the fixture `test\Test.jpg`. To see the Linux path,
  signal the process: `kill -SEGV <pid>` writes a report whose code is `SI_USER` and whose thread is the one the kernel
  chose, and a signal sent to one thread, with `tgkill`, is reported on that thread. The test program installs no
  reporter, so its crashes leave no report.

An attributed crash needs three things that agree: the faulting instruction, a mechanism in our code that produces it,
and something in the log or the dump's globals that says this configuration took that path. Two out of three is a
hypothesis.

## 8. Linux reports

libdesktop's handler for SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT and SIGTRAP wakes the reporter's thread, which writes
one text file per crash into the data folder - `$XDG_DATA_HOME/diffractor`, `~/.local/share/diffractor` where that is
not an absolute path, `~/.var/app/com.diffractor.Diffractor/data/diffractor` in a Flatpak, or the `-profile:` folder -
as `diffractor-crash-<yyyymmdd>-<hhmmss>-<process>.txt` (UTC). It is written as `.txt.part`, readable by its owner
alone, and renamed once whole. The reporter's thread then calls `df_on_crash`, and the faulting thread, which waits for
it twenty seconds at most, lets the signal end the process, so the exit status and any core dump are the system's. Where
the reporter's thread could not be started, the handler writes the report itself and the application is not told. The
handler has a stack of its own on the thread that installed the reporter, the main thread, so a stack overflow there is
reported too; a worker that overflows its stack is ended unreported.

```
libdesktop crash report 1
application: Diffractor
executable: /app/lib/diffractor/diffractor
build-id: none
started: 1767225600
process: 4242
time: 1767225914
uptime: 314
signal: 11 SIGSEGV
code: 1 SEGV_MAPERR
address: 0x0000000000000008
thread: 4243
thread-name: media decode_vi
pc: 0x000055d0c1e0a5c0
sp: 0x00007f3a2bffe9d0
-- text 158
Release: 1.27.5
...
```

The header says what ended the process and where. Diffractor gives libdesktop no build id, so `build-id` is `none`: the
release and build in `-- text`, and the `executable` - `/usr/lib/diffractor/diffractor` from the Debian package,
`/app/lib/diffractor/diffractor` in a Flatpak - say which build it was. `code` is always there, with its name where it
has one, and `address` for a fault that has one. There is no `system` or `load-base` line. The rest are sections:

| Section | Holds |
|---|---|
| `-- text` | What Diffractor told its report at startup ([section 1](#1-what-a-report-contains)) |
| `-- work` | One per file a worker had open: the stage and the path. These paths stay on the machine |
| `-- log` | The last 16 KiB the log was given, from the start of a line |
| `-- status` | `/proc/self/status`: `VmRSS` and `VmPeak` say whether the process ran out of memory |
| `-- maps` | `/proc/self/maps`: what was mapped where, which turns an address into an offset in a binary |

What is sent is the report without its work, with only the executable and shared libraries named in the memory map - a
decoder's mapped photo is the user's, and its line says `(file)` - and with the account name in a path replaced by
`%user%`, as the log does. The files that were open go in the message by type and stage, as the log lists them.

**Symbolizing.** A report holds the faulting `pc` and `sp`, and no backtrace: it resolves to the faulting function, and
to its line where there is debug information, and the log and the work say what led there.

1. Find the build by `-- text`'s `Release` and `Build`, and keep the binary and debug information of every build handed
   out. A Release build from source compiles Diffractor's own code without `-g`, so that code resolves to function
   names, from the binary's symbol table, and not to lines. `./dd deb` strips the debug information there is - the
   vendored libraries' - into `diffractor_<version>_<arch>.debug` beside the package, which the binary names. A
   Flatpak's is in its `com.diffractor.Diffractor.Debug` extension, which the bundle leaves out and the repository it
   was built in keeps ([packaging](../packaging/flatpak/README.md)).
2. The executable's first line in `-- maps`, the one at offset `00000000`, starts at its load base; `pc` less that base
   is where the fault is in the binary:

   ```bash
   addr2line -f -C -i -p -e diffractor 0x1e0a5c0   # pc - load base: the faulting instruction
   ```

3. A fault in a library - its line in `-- maps` names it - is resolved the same way, against that library's own base and
   debug information, which the distribution ships as a `-dbgsym` package.

Read the `thread-name` first. Diffractor names `database`, `map tile database`, `media read`, `media decode_video` and
`media decode_audio`, and libdesktop `agent input`, `http session` and `crash reporter`; Linux cuts a name to 15 bytes,
so `media decode_video` is `media decode_vi`. A pool worker, which runs Diffractor's queues, has no name of its own, and
Linux reports the one it inherited from the thread that started it. The `Open file` lines say which type of file a
worker had open, and in which stage. The faulting frame is no more the culprit here than on Windows
([section 7](#7-attribution)).

## Where this lives

| Crash-handling subject | Source |
|---|---|
| Asking for the reporter, and what a crash does in the process: the skip list and the log's tail | `df_app_config` and `df_on_crash` in [app.c](../src/app.c) |
| What a run tells its report, and what the next start does with the reports: the skip list, and send, remove or keep | [app_crash_report.c](../src/app_crash_report.c) and [app_crash_report.h](../src/app_crash_report.h), called from [app.c](../src/app.c) |
| The open-file list a fault records, and its bounds | [util_crash_files_db.c](../src/util_crash_files_db.c) and [util_crash_files_db.h](../src/util_crash_files_db.h) |
| The zip's compressor | `df_deflate_raw` in [util_zip.c](../src/util_zip.c) |
| Support's report | `df_send_info` in [app_dialogs.c](../src/app_dialogs.c); `df_frame_calc_app_info` in [app.c](../src/app.c) |
| Installing the reporter for a run | libdesktop's [pf_core.c](../../libdesktop/src/platform/pf_core.c) and [app.h](../../libdesktop/include/libdesktop/platform/app.h) |
| A Windows report: the exception filter and the C runtime's fatal paths, the reporter's thread, the report and the minidump | libdesktop's [crash_win.c](../../libdesktop/src/sys/app/win/crash_win.c) |
| A Linux report: the signal handler, its stack, the reporter's thread and the file | libdesktop's [crash_posix.c](../../libdesktop/src/sys/app/posix/crash_posix.c) |
| A report's header and sections, what of it is shared, and finding, reading and tidying reports | libdesktop's [crash.c](../../libdesktop/src/sys/app/crash.c), [crash_files.c](../../libdesktop/src/sys/app/crash_files.c) and [crash.h](../../libdesktop/include/libdesktop/sys/crash.h) |
| A report's message, its zip and the post, and which reports are sent, removed or kept | libdesktop's [web_crash.c](../../libdesktop/src/web/web_crash.c) and [crash.h](../../libdesktop/include/libdesktop/web/crash.h) |
| The graphics crash guard, and the fallback from hardware decoding | libdesktop's [pf_guard.c](../../libdesktop/src/platform/pf_guard.c); `apply_gpu_crash_guard` in [app.c](../src/app.c) |
| The safe start after two unsettled launches | [app.c](../src/app.c); `df_decide_startup` in [app_settings.h](../src/app_settings.h), `df_settings_reset_presentation` in [app_settings.c](../src/app_settings.c) |
| The log | libdesktop's [log.c](../../libdesktop/src/sys/app/log.c) and [log.h](../../libdesktop/include/libdesktop/sys/log.h) |
| The performance summary | `df_log_perf_summary` in [app_perf.c](../src/app_perf.c) and [app_perf.h](../src/app_perf.h) |
| SDK symbol-store discovery and publishing | `Get-SymStore` and `Add-ToSymbolStore` in [tools/diffractor.ps1](../tools/diffractor.ps1), checked by [test_release_tools.ps1](../tools/test_release_tools.ps1) |
| Debugging a reproducible crash in Visual Studio (`.\dd.ps1 vs-debug`) | `Open-VisualStudio` in [tools/diffractor.ps1](../tools/diffractor.ps1) |
| Deliberate crashes in a Debug build | `debug_action` in [app_mcp_ui.c](../src/app_mcp_ui.c); `df_frame_run_test_action` in [app.c](../src/app.c) |
