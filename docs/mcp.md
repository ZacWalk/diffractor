# Agent sessions

Diffractor started with `-mcp` serves its tools over the Model Context Protocol (MCP) on stdin and stdout, one JSON-RPC
message a line, to the client that started it. The tools search the library, read files, check and render Movie
projects, import a folder as Import does, drive the window - commands, tasks, dialogs, selection and input - take
screenshots, record the window, play tutorial scripts and run the developer's checks. `-tool:` calls one of them once
from the command line.

libdesktop's agent mode ([mcp.md](../../libdesktop/docs/mcp.md)) serves the session: the switches, the tiers and how
they hold, the window made out of sight, jobs and waiting, the generic tools - `status`, `diagnostics`, `help`,
`snapshot`, `act`, `screenshot` and the rest - `-tool:`, and the Python client that drives a session. This document owns
what is Diffractor's: what its session may do and keeps to itself, its window and index, its own tools, the tasks they
work, tutorials and recordings. The other switches are the [README](../README.md#command-line)'s; the `.dfv` format is
[movie](movie.md#6-project-files)'s, as is what the Movie tools check and report, YouTube Shorts included
([movie](movie.md#9-checking-and-rendering-without-the-window)); faces are [faces](faces.md)'s; and the tutorial script
language is the `help` topic `dft`, whose reader [app_tutorial.h](../src/app_tutorial.h) declares.

## 1. Starting a session

A client starts Diffractor as a process and talks to it over its pipes. The installer puts Diffractor in
`%LOCALAPPDATA%\Diffractor` - `diffractor64.exe`, or `diffractor32.exe` from the 32-bit setup - and the Microsoft Store
app answers to `diffractor.exe` on the path. GitHub Copilot reads its servers from
`%USERPROFILE%\.copilot\mcp-config.json`:

```json
{
  "mcpServers": {
    "diffractor": {
      "type": "stdio",
      "command": "C:\\Users\\<you>\\AppData\\Local\\Diffractor\\diffractor64.exe",
      "args": ["-mcp", "-mcp-allow:capture"]
    }
  }
}
```

Other clients take the same `command` and `args`, as libdesktop's section "Starting a session" shows
([mcp.md](../../libdesktop/docs/mcp.md)). `-mcp-ui` says where the window is and `-mcp-allow` grants tiers (section 2),
in `args` only as the work needs them. `-profile:<folder>` and `-collection:<folder>`
([README](../README.md#command-line)) keep a session's settings, index and collection apart from the user's.

Start with `status` and `help`. Diffractor's `status` adds the profile - "the user's own" where none is given - the
cache folder and the collection; `settings_saved`, which is false; the window's `presence` (`none`, `offscreen` or
`visible`) and whether it is `made`; the tools `withheld` and the tier each needs; and the index: whether it has started
and is ready, its items and folders, and what keeps it busy. Its `help` adds the topics `search` (the address box's
language), `dfv` (Movie projects) and `dft` (tutorial scripts), and its own `tiers`.

## 2. What a session may do

A session reads by default; the client's configuration, which is the user's, grants more:

| Tier | Allows |
|------|--------|
| (none) | The session's own tools, searching, reading files, checking Movie projects, the window's state, commands that change nothing outside the window, navigation and selection, filling in a task's panel, and cancelling a dialog |
| `write` | Changing files or the face book: `movie_render`, `import_files`, `ui_input`, `ui_act`, `faces_data`, and the commands, dialog buttons, check boxes, fields and menu rows that can change files, the face book, the clipboard or the system; `tutorial_run` needs it as well as `capture`, as does a recording over a file already there, and saving a screenshot to a file needs it |
| `capture` | Pictures of the screen and of the user's media: `screenshot`, `record_start`, `record_mark`, `record_stop` and `tutorial_run` |
| `network` | Reaching the network: update checks, crash reports and map tiles |
| `dev` | The developer's tools: `run_tests`, `validate_translations`, `generate_docs`, `duplicate_report`, and in a Debug build `debug_action` |
| `launch` | Opening another program, a folder or a web page on the user's desktop: the help, a file's folder, the file browser, a map, Open with, and an address in a panel's text |

The tiers hold however a command is reached, as libdesktop's section "What a session may do" says
([mcp.md](../../libdesktop/docs/mcp.md)). [app_mcp.c](../src/app_mcp.c) gives each of Diffractor's commands its tier:
those that change files, the face book, the clipboard or the system need `write`, and those that open the help, a file's
folder, the file browser, a map or Open with need `launch`. So does an address in the panel's text, which `ui_controls`
lists as a link that needs `launch` and `ui_act` will not press without it
([selection controls](selection-controls.md#text-to-read)). `command_run` refuses `exit` - closing the session's input
ends the session - and `tool_scan`, which works a scanner through the system's own windows; where Diffractor updates
itself, it refuses `info_new_version`, which installs another version, and `info_check_for_updates` needs `network`.
Steps of `ui_input` or `tutorial_run` that would run a refused command are refused before any is played. The window's
own Close is left to whoever watches a visible session.

The session uses the user's own profile unless started with `-profile`, and saves no settings: what it changes lasts
only as long as it runs. It shares the user's index, so it refuses to make its window while another Diffractor has the
same profile open; `-profile` gives it one of its own. It neither hands its start to a Diffractor already running nor
takes what another start hands on, so the user's next open never lands in its window. It shows no disc burner. What
Windows asks itself while work waits on it - the shell's confirmation, or a file held open by another program - reaches
the agent as a dialog to answer (section 4). Without `launch` it opens no other program, folder or web page, whatever
asks, and the log says what was not opened; without `network` it sends no crash report, even if its Options page asks
for them.

## 3. The window

The tools that need the window - the library's, the face tools and the window's, but for `wait_until_idle` and
`coverage` - make it and load the index when the first of them is called; the others do not. Before the window is made,
as after, the session is in the user's language: the words its tools answer with, and the names they make. A window out
of sight is drawn by the software renderer and plays nothing aloud. `window` sizes it - `width` and `height`, at least
100 pixels each - and answers with its size and whether it is maximised and visible; screenshots and recordings are made
at its size.

A recording films the window as the screen shows it, so it needs `-mcp-ui:visible`. While it records, the window is held
above the others unless `record_start`'s `present` is false; keep the screen unlocked. On Linux a recording is the
window's own pixels, as its software renderer draws them: a menu or a bubble, which is a window of its own there, is not
in it, the system's pointer is drawn as an arrow whatever its shape, and the window is not held above the others. A
script's pointer and clicks are drawn in on both.

## 4. Long work, waiting and dialogs

Long work runs as a job, as libdesktop's section "Long work and waiting" says ([mcp.md](../../libdesktop/docs/mcp.md)).
The Movie, import and developer's tools, `search` and `location_suggest` run on Diffractor's agent queue
(`DF_QUEUE_AGENT`), `item_info` and `faces_data` on its work queue, and `ui_input` and `tutorial_run` on the window's
loop. `job_cancel` answers the call at once, saying it was cancelled: the stage running stops where it next checks, and
those yet to run are skipped. A render it stops leaves no movie behind. Closing cancels every job and fails each call
still waiting, saying the job stopped without an answer or could not start. A job is refused while Diffractor is
closing, without the memory to start it, or while too many are running: wait for one to finish, or `job_cancel` it.

A dialog the system shows itself while work waits on it - Windows does; on Linux the system puts up none - is listed
last among the dialogs, as the one in front, and marked `system`: it has a title, text and buttons, and no fields or
check boxes to set. Diffractor asks what it can before calling the system
([product](product.md#metadata-editing-and-files)), but Windows still asks where only it knows, as when another program
holds a file open or a delete cannot use the Recycle Bin after all. `dialog_respond` presses its buttons by their text
or cancels it.

Diffractor's `wait_until_idle` replaces libdesktop's. It waits until nothing is busy for `quiet_ms` (50 by default)
together, or until `timeout_s` - or `timeout_ms`, where `timeout_s` is not given; 50 seconds by default - has passed.
Its `busy` list names what holds it, as `status` does: loading the index, scanning, searching, indexing, making
thumbnails, loading media, acting out steps, running a task, working out the review, and waiting on a dialog the system
shows. Any dialog ends the wait at once, since nothing settles until it is answered. It answers with `idle`, `waited_s`,
`busy`, the dialogs and the open menu. Call it before a screenshot, or after starting work whose effects are to be read.

## 5. The tools

Diffractor offers libdesktop's tools (its section "The tools", [mcp.md](../../libdesktop/docs/mcp.md)), and its own:

| Area | Tools | Tier |
|------|-------|------|
| The library | `search`, `item_info`, `location_suggest` (section 6) | (none) |
| The window | `navigate`, `select`, `ui_state`, `ui_controls`, `command_run`, `menu_respond`, `dialog_respond`, `coverage`, `window`, `wait_until_idle` | (none) |
| | `ui_input`, `ui_act` | `write` |
| Tasks | `task_state`, `task_set` (section 6) | (none) |
| Import | `import_files` (section 6) | `write` |
| Faces | `faces_state`, `faces_select` | (none) |
| | `faces_data` | `write` |
| Pictures | `record_start`, `record_mark`, `record_stop` | `capture` |
| | `tutorial_run` (section 7) | `capture` and `write` |
| Movie | `movie_check` | (none) |
| | `movie_render` | `write` |
| The developer's | `run_tests`, `validate_translations`, `generate_docs`, `duplicate_report`, and in a Debug build `debug_action` | `dev` |

Each tool's description and input schema, from `tools/list`, are its reference, and paths are full paths. `navigate`,
`select`, `task_set`, `ui_input` and `tutorial_run` refuse while a dialog or a menu is open.

`search` searches as the address box does, without changing the window, and answers with how many items match and a page
of them: each one's kind, size, dates, dimensions and rating, the set of copies it belongs to, and with `metadata`
everything the index knows of it, in order of path, of when each was taken (`created`) or of the sets of copies
(`duplicates`). `item_info` says what Diffractor reads from one file: from the index where it has read the file since it
last changed, otherwise from the file itself. `navigate` shows a folder - one ending in `**` with its subfolders - or a
search, as the address box does; `select` selects by file name, or by full path where files of one name in different
folders are shown.

`diagnostics` adds Diffractor's facts - its version and system, its memory and peak memory, the items and folders
indexed, duplicates and hashes, the jobs running, and whether it is indexing, searching or closing - and its counters:
queries and their time, files scanned and loaded, decodes and metadata errors, the items and thumbnails written to the
database, and the thumbnails planned and those that failed to load. `ui_state`, `command_run` and the tools that act
answer with the view: the view shown and whether it fills the screen, the search, how many items it finds and shows, the
first of them and of the selection, and the media shown - where it is, whether it plays, and the stretches its scrubber
marks for the faces a search found it by (`found`) - with the dialogs and the open menu. What Diffractor tells
libdesktop's tools it shows is the same view, with whether steps are being acted out (`acting`) and, while the window
records, for how long (`recording`).

`ui_input` acts out steps in the window as a user would, in a tutorial script's scene language:
`point tile 'IMG_1.jpg'`, `click`, `double-click`, `right-click`, `drag at 0.5 0.5`, `wheel down 3`, `type 'beach'`,
`text 'a caption'`, `key escape`, `command view_fullscreen`. A pointer aims at `address`, `sidebar`, `types`, `map`,
`calendar`, `items`, `preview` or `view`, or at `month yyyy-mm`, `button <command>`, `tile '<name>'` or `at x y`. The
pointer and keys are given to the window as its own input, so they reach what a user's would, and the pointer it draws
shows where, in a recording too; the user's own pointer and keyboard are not used. Each call starts with the pointer
hidden, so a click follows a point in the same call. It names the steps that found nothing to act on, and a dialog or
menu that opens ends the steps.

`ui_controls` lists the controls the window shows, each by an `id` of the form `<scope>/<kind>[/<key>]/<name>`. The
scope is `title`, `status`, `sidebar`, `panel` (a task's), `view`, `media`, `menu`, `dialog` or `popup`; the kind is
`button`, `edit`, `check`, `radio`, `slider`, `combo`, `link`, `item`, `label`, `row`, `canvas`, `tab` or `control`; and
a gallery heading's buttons and links, and any controls sharing a scope, kind and label, carry their key or node id,
which tells them apart. So
`title/edit/address` is the address box, `status/button/Rotate clockwise` a button on the status bar,
`panel/edit/Folder` a task's field and `sidebar/row/Last 7 days` a sidebar row; `view/content/<view>` is the view
itself, and `media/part/...` the parts of an item shown alone, its rating among them where the file can be edited. Each
control has its `label`, `text` and `command`, whether it is `enabled`, `selected` (a sidebar row) or `checked`, whether
it is scrolled out of sight (`scrolled_away`), and its `bounds` in window pixels. `scope` and `contains` - matched
against the id, label, text or command, whatever the case - narrow the list, and `limit` shortens it. The title bar's
buttons run `menu_main`, `view_minimize`, `view_maximize` or `view_restore`, and `exit`.

`ui_act` works a control by its `id`: `press`, the default; `set` or `set_text`; `set_value`; `toggle`; `type`, which
focuses it, selects all and types `text`; or `key`, which focuses it and presses the chord `key`. A sidebar row is
selected, a control scrolled out of sight is scrolled to first, and `view/content/<view>` takes the keyboard to the
view. It answers as `ui_state` does.

`command_run` runs a command by the name [app_commands.c](../src/app_commands.c) gives it, as its menu row or key would;
`menu_main` opens the main menu. An unknown name fails, a command the session's tiers do not allow says which tier it
needs and why, and a disabled one says why. It answers with the view, the dialogs, the open menu and its `state`:
`done`, or `waiting_for_dialog`. `menu_respond` chooses a row of the open menu by its `command` or by its `row` text, or
cancels the menu. `dialog_respond` answers the dialog in front: `fields` sets its edits and spin boxes by name - a
dialog with one edit names it by its title - `checks` toggles its check boxes and switches, `choose` selects a row of
its list and opens it where no `button` is given, `button` presses a button, and `cancel` presses Escape; it waits, for
up to 50 seconds, until the dialog closes or another takes its place. Each of Diffractor's dialogs is listed with its
title, text, buttons and `rows`, the list it shows: the people the face-naming dialog offers, for one, the likeliest
first and chosen. The open menu is listed as its levels of rows, each with its text, command and whether it is enabled.

`coverage` counts what the session has exercised - each command run, how often and from which menus, and the controls
used - so a sweep that presses every button knows what it has missed; [sweep_mcp.py](../tools/sweep_mcp.py) is one
([testing](testing.md#the-sweep)).

The face tools work [faces](faces.md) as a user does. `faces_state` says whether face search is on for photos and for
videos, whether it is paused and whether scheduling failed after retry (`schedule_failed`); how far it has read -
the pictures read and left, those that could not be read and
those waiting for their drive - how many faces it found, with those hidden and those marked not faces counted apart, and
whether it has settled; and how the face book is kept (`keeping`, [faces](faces.md#64-the-face-database)), its marks and
its people. With Faces open it lists the People rows, Unknown and Hidden among them, the folder Unknown is limited to
(`scope`, null for all of it: [faces](faces.md#96-a-folders-faces)), a page of faces under their headings, with each
heading's **Confirm all**, **Name all**, **Hide all** or **Mark all as not faces**, and which commands can run. Each
face has its file, its quality, whether it is confirmed, named, suggested or unknown (`member`) and its `score`, whether
it is selected, hidden, marked not a face (`not_a_face`) or probably not one (`probably_not_a_face`), where it is in the
window (`at`), a suggestion's shortcuts and where each is for `ui_input` to press, and a video face's `time` in seconds.
With a picture or video open it lists that item's faces instead: whom each is, whether only offered or suggested, and
where it is as fractions of the window - its centre `at` and its outline `box` - and for a video the `time` of its
frame, whether the video is paused there (`on_frame`), and the stretches it is `seen` in. `wait_s` waits for the scan
and suggestions to settle. `faces_select` selects People rows by index (`rows`) or by key or title (`people`), then
faces on that page (`cells`). `faces_data` saves the face book to a CSV file (`export`) or reads one into it (`import`),
as Export face data and Import face data do without their file pickers. Face search is turned on as a user does:
`ui_act` on `panel/check/Scan for faces in photos` or `panel/check/Scan for faces in videos`, then `dialog_respond`.

## 6. Tasks

The task views - Sync, Import, Locate, Tags, Rename, Convert, Metadata and Adjust Date, and Edit, Movie and Options -
each show a panel of settings beside their work. `command_run` opens one by its command: `tool_sync`, `tool_import`,
`tool_locate`, `tool_tag`, `tool_rename`, `tool_convert`, `tool_edit_metadata`, `tool_adjust_date`, `tool_edit`,
`tool_movie` or `options`; a task that works on the selection works on what `select` chose.

`task_state` reads the task shown: its title, its commands and whether each can run now - and if not, why, and the tier
it needs - its status line and progress, and its panel's text, check boxes and fields. A field is named by its own name,
or else by the nearest text, heading or check box before it; it is an edit, a slider or a date, and a date holds
`yyyy-mm-dd hh:mm:ss`. `task_set` fills the panel in as a user would - check boxes and radio buttons by their text
first, which can show or enable the fields beneath them, then those fields by their name - and changes no files.
Convert, Rename, the Tags review and Locate's places from nearby photos work their review out again as their settings or
the selection change; `select` and `task_set` answer once it is worked out, or after 5 seconds with it still to come,
which `wait_until_idle` waits for.

A task reviewed before it runs plans with its Analyze command and shows the plan as rows - for Sync, the action, local
and remote file of each - which `task_state` names a page at a time, narrowed to the rows with a cell holding
`contains`, or holding it in one `column`. Empty cells keep their place, so a row's values line up with the column
names. Its Run command, which needs `write`, does what the plan says, and the rows then say what it did to each. A
session without `write` can open, fill in, analyze and review every task, and run none.

`import_files`, which needs `write`, imports a folder as Import's Analyze and Run would, without the window and from the
command line too (section 10), by the rules [product](product.md#guided-operations) gives such an import: into Import's
destination and folder structure, moved or copied as its Move says and named as its collision setting says, unless the
call gives its own `destination`, `structure`, `move` or `collision` (`skip`, `auto_rename`, `replace` or `block_run`).
It copies only what no import, the window's or its own, has taken before, so it can run on a schedule, and nothing where
Import would ask first: a file it would replace, or a name Block run finds taken. It answers with how many files it
imported and into which folders, how many it left as imported before, as at the destination already or, where Import's
Skip files that are not photos, videos or audio is on, as not media, and each file that failed or folder it could not
list, with why.

Locate proposes for the selection the place of the item in focus or, where that has none, of the item the window shows
with a place taken nearest in time to it. `location_suggest` finds where that applies across a search: of the photos and
videos it finds that say when they were taken but not where, those taken within `max_gap_minutes` (15 by default) of an
item with a place, grouped by the one taken nearest each - with its path, coordinates and place - and a search that
shows them together. A group is placed by navigating to its search, selecting its items by path and running
`tool_locate`, whose proposal `task_state` shows in the status line - the coordinates and the place, then the bearing -
then `locate_run`. Locate's own review of the selection's groups, behind its panel's link Places from nearby photos
([locations](locations.md#places-from-nearby-photos)), labels each group's check box `<place> · <date>`, for `task_set`
to tick; `locate_run` then places the ticked groups as one change, and `locate_undo`, which also needs `write`, takes
those places out again.

## 7. Tutorial videos

A tutorial script (`.dft`) sets a scene, then plays beats: a line of narration each, and the steps shown while it is
spoken. A beat lasts as long as `narration/<script>/<beat>.timing`, beside the script, says its narration takes, or,
where there is no such file, as long as its text takes at 15 characters a second, and 0.4 seconds more. `tutorial_run`
plays a script given by its path or its text. With `record`, it films the window to that MP4 and writes where each beat
starts beside it, one `<seconds><TAB><beat>` a line in `<movie>.markers.txt`, for the narration to be laid under the
film; without, it rehearses. Its answer counts the steps that found nothing to act on. A dialog or menu that opens is
waited out, for a script cannot answer one, and the player says so.

`record_start`, `record_mark` and `record_stop` film the window for any other purpose: `record_start` takes the MP4's
full `path`, and `seconds`, `pointer` (true by default) and `present`, and is refused while steps are being acted out;
`record_mark`'s names go to the markers file in the same way. A recording runs at 30 frames a second - a rate Movie
renders at, so a recording joins a movie with no frame repeated or dropped unevenly ([movie](movie.md#7-rendering)).
Windows writes the film as H.264 through Media Foundation, and Linux as AV1 through libaom, in FFmpeg's MP4.

A tutorial made with a collection of its own is the same on every machine: `-collection:<folder>` with the pictures it
shows, and `-profile:<folder>` for its settings.

## 8. Screenshots

`screenshot` is libdesktop's (its section "Screenshots", [mcp.md](../../libdesktop/docs/mcp.md)); Diffractor saves one
as JPEG (`.jpg`, `.jpeg` or `.jpe`), WebP, JPEG XL or AVIF as well as PNG, by the path's extension, with libfiles'
encoders. Pictures for the documentation take a session with `-mcp-allow:capture` - and `write`, for `resize_window`,
`ui_input` and a picture Diffractor saves - a collection and profile of its own, then `navigate`, `select`,
`command_run` and `ui_input` to set the scene. libdesktop's [mcp_client.py](../../libdesktop/tools/mcp_client.py) sizes
the window with `--size`, saves a PNG itself, compressed again, and has Diffractor save any other type. The README's
`screenshot.webp` is one, of the sample collection in `C:\diffractor\collection` with a copy of its profile:

```powershell
Copy-Item C:\diffractor\Profile C:\Temp\diffractor-shot -Recurse
python ..\libdesktop\tools\mcp_client.py --exe .\exe\diffractor64.exe --allow write,capture --size 1415x874 `
  --args "/profile:C:\Temp\diffractor-shot" "/collection:C:\diffractor\collection" --call wait_until_idle timeout_s=120 `
  --call navigate "to=C:\diffractor\collection" --call wait_until_idle `
  --call select "names=2021-01-05 18.45.43.jpg" --call wait_until_idle --call screenshot path=screenshot.webp
```

## 9. Testing and diagnostics

`run_tests` runs the test suite, or the tests a `filter` names, in the test program a development build puts beside
Diffractor - its name with `-tests` after the stem, as `diffractor64-tests.exe` - given `-test:<filter>`, and answers
with how many passed and why each failure failed, its progress counted as each test reports; where there is no test
program it fails, saying the tests run from a development build. `validate_translations` runs Diffractor with
`-validate-po`, which checks every catalog in `languages` against the strings it shows. `diagnostics` and `log_read` say
what Diffractor is doing and what it costs: ask before and after an action to see what changed. The suite and its
taxonomy are [testing](testing.md)'s.

`.\dd.ps1 test` drives sessions end to end with [test_mcp_session.py](../tools/test_mcp_session.py), against the program
it built. The first covers the handshake each era of client uses, the tool list and the tools withheld, a Movie project
checked without a window, the window made out of sight by the first tool that needs it, the index searched, the window's
controls listed and a menu opened, read and cancelled, a screenshot and the paints `diagnostics` counts, task panels
filled in and reviewed - fields a check box shows or enables among them - and a run refused without `write`, a place
suggested from the photo taken nearest in time and proposed by Locate, a tool's argument refused, and the end of input
ending the session. The second, which may write, types a search into the address box as a user does, waits while a large
photo is read and decoded, reads back a file Convert has just written, imports a folder twice, taking nothing the second
time, and meets the prompt Windows shows when Delete finds a file held open: listed with the dialogs, ending a wait, and
cancelled. A third, over libfacedetection's sample photographs where a build has fetched them, turns face search on for
photos and then videos, names faces, confirms one suggestion and rejects another, hides a face and shows it again, joins
two people and separates them, and saves the face book to a file, which a fourth, with a profile of its own, reads in
over the same photos renamed and copied. One in a French profile imports a folder without making its window, naming the
folders it makes in French.

The [MCP sweep](testing.md#the-sweep), run separately with [sweep_mcp.py](../tools/sweep_mcp.py), reports which commands
and controls it exercised and why others were skipped, where the session test checks specific outcomes.

## 10. A single call from the command line

`-tool:<name> name=value ...` calls one tool once, without a session, and exits, as libdesktop's section "A single call
from the command line" says ([mcp.md](../../libdesktop/docs/mcp.md)): its result on stdout, what it reports on stderr,
and an exit code of 0 for a result, 1 for the tool's error and 2 for a call that could not be made. The tools that need
the window need a session. A tool whose long work runs as a job answers once the job does, and a job that could not
start or stopped without an answer exits with 1, saying why.

```powershell
& .\exe\diffractor64.exe -tool:movie_check projects=D:\Projects 2>&1 | Out-Host
& .\exe\diffractor64.exe -tool:movie_render "projects=D:\My Projects\trip.dfv" output=D:\Movies 2>&1 | Out-Host
& .\exe\diffractor64.exe -tool:import_files source=E:\DCIM destination=D:\Photos 2>&1 | Out-Host
```

Piping into `Out-Host` makes PowerShell wait for this GUI-subsystem executable and show what it writes. `import_files`
reads the profile's Import settings and language, as the window starts with them, and keeps the import history in the
profile's index database; the [README](../README.md#command-line) has it run by Task Scheduler.

## Where this lives

- [app_mcp.h](../src/app_mcp.h) and [app_mcp.c](../src/app_mcp.c): what Diffractor tells libdesktop's agent host - its
  guidance and help topics, its window and index made when a tool needs them, each command's tier, what keeps it busy,
  what `status`, `diagnostics` and the view add, and the picture types a screenshot is saved as.
- [app_mcp_tools.c](../src/app_mcp_tools.c): the Movie, import, developer's and library tools, and the jobs they run on
  `DF_QUEUE_AGENT`; `location_suggest` groups what [model_index_summary.c](../src/model_index_summary.c) answers.
- [app_mcp_ui.c](../src/app_mcp_ui.c): the window's tools - navigation and selection, the controls, commands, menus and
  dialogs, `ui_input` and tutorials, task views, recordings and `wait_until_idle`.
  [app_mcp_faces.c](../src/app_mcp_faces.c): `faces_state`, `faces_select` and `faces_data`.
- [app.c](../src/app.c) and [app_command_line.h](../src/app_command_line.h): the switches, the session's setup and its
  window's startup. [app_settings.c](../src/app_settings.c): `-profile`, which keeps the settings in its folder.
- [app_tutorial.h](../src/app_tutorial.h) and [app_tutorial.c](../src/app_tutorial.c): tutorial scripts, and the player
  that acts them and `ui_input`'s steps out; [app_record.h](../src/app_record.h) and
  [app_record.c](../src/app_record.c): the pointer, click ring and markers a script makes the same on both platforms,
  and the recorder of a window's own pixels; [platform_win_record.c](../src/platform_win_record.c) and
  [platform_linux_app.c](../src/platform_linux_app.c): filming the window on Windows and on Linux.
- [app_movie_batch.c](../src/app_movie_batch.c), [app_dup_report.c](../src/app_dup_report.c) and
  [app_gen_docs.c](../src/app_gen_docs.c): the work the Movie and developer's tools run.
  [app_import_batch.c](../src/app_import_batch.c): the import `import_files` runs, and the history it shares with the
  window's Import in [model_db.c](../src/model_db.c).
- [app_commands.c](../src/app_commands.c): every command's name. [ui_dialog.h](../src/ui_dialog.h): the dialogs showing,
  which the tools describe and answer.
