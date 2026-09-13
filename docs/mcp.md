# Agent sessions

Diffractor started with `-mcp` serves its tools over the Model Context Protocol (MCP) on stdin and stdout, one
JSON-RPC message a line, to the client that started it. The tools search the library, read files, check and
render Movie projects, import a folder as Import does, drive the window - commands, tasks, dialogs, selection and
input - take screenshots, record the window, play tutorial scripts and run the developer's checks. `-tool:` calls one
of them once from the command line.

libdesktop's [MCP server](https://github.com/ZacWalk/libdesktop/blob/main/docs/mcp.md) serves the session: the
switches, the tiers and how they hold, the window made out of sight, jobs and waiting, dialogs and menus, the tools
any window answers - `ui_state`, `ui_controls`, `ui_act`, `command_run`, `dialog_respond`, `screenshot` and the rest
- `-tool:`, and the Python client that drives a session. This document owns what is Diffractor's: what its
session may do and keeps to itself, its window and index, its own tools, the tasks they work, tutorials and
recordings. The other switches are the [README](../README.md#command-line)'s; the `.dfv` format is
[movie](movie.md#6-project-files)'s, as is what the Movie tools check and report, YouTube Shorts included
([movie](movie.md#9-checking-and-rendering-without-the-window)); faces are [faces](faces.md)'s; and the tutorial
script grammar is in [app_tutorial.h](../src/app_tutorial.h).

## 1. Starting a session

A client starts Diffractor as a process and talks to it over its pipes. The installer puts Diffractor in
`%LOCALAPPDATA%\Diffractor`, and the Microsoft Store app answers to `diffractor.exe` on the path. GitHub
Copilot - in VS Code and the Copilot CLI - reads its servers from `%USERPROFILE%\.copilot\mcp-config.json`:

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

A workspace's `.vscode/mcp.json` takes the same entry under `servers`; Claude Desktop's
`claude_desktop_config.json` and Cursor's `mcp.json` take its `command` and `args` under `mcpServers`. `-mcp-ui`
says where the window is and `-mcp-allow` grants tiers (section 2), in `args` only as the work needs them.
`-profile:<folder>` and `-collection:<folder>` ([README](../README.md#command-line)) keep a session's settings,
index and collection apart from the user's.

Start with `status`, which says what the session was started with and how the index stands, and `help`, which
explains the search language, the `.dfv` and `.dft` formats and the tiers.

## 2. What a session may do

A session reads by default; the client's configuration, which is the user's, grants more:

| Tier | Allows |
|------|--------|
| (none) | The session's own tools, searching, reading files, checking Movie projects, the window's state, commands that change nothing outside the window, navigation and selection, and cancelling a dialog |
| `write` | Changing files or the face book: `movie_render`, `import_files`, `ui_input`, `ui_act`, `faces_data`, and the commands, dialog buttons, check boxes, fields and menu rows that can change files, the face book, the clipboard or the system |
| `capture` | Pictures of the screen and of the user's media: `screenshot`, the `record_*` tools and `tutorial_run`, which needs `write` as well, as does saving a picture or a movie over a file already there |
| `network` | Reaching the network: update checks, crash reports, map tiles, dictionaries |
| `dev` | The developer's tools: `run_tests`, `validate_translations`, `generate_docs`, `duplicate_report`, and in a Debug build `debug_action` |
| `launch` | Opening another program, a folder or a web page on the user's desktop: the help, a file's folder, a map, Open with, and the links that open a web page |

The tiers hold however a command is reached, as libdesktop's agent mode
[says](https://github.com/ZacWalk/libdesktop/blob/main/docs/mcp.md#what-a-session-may-do). Diffractor's commands
need what [app_mcp.cpp](../src/app_mcp.cpp)'s `rule_of` says: those that change files, the face book, the
clipboard or the system need `write`, and those that open the help, a file's folder or a map need `launch`. So
does an address in the panel's text, which `ui_controls` lists as a link that needs `launch` and `ui_act` will not
press without it ([selection controls](selection-controls.md#text-to-read)).
`command_run` refuses `exit` - closing the input ends the session - and the commands that work through the
system's own windows or install another version. Steps of `ui_input` or `tutorial_run` that would run a refused
command are refused before any is played. The window's own Close is left to whoever watches a visible session.

The session uses the user's own profile unless started with `-profile`, and changes nothing the user's next start
finds: settings it changes last only as long as it runs. It shares the user's index, so it refuses to make its
window while another Diffractor has the same profile open; `-profile` gives it one of its own. It takes no file
opened from Explorer, so the user's next open never lands in its window. It shows no system dialog it can avoid -
nobody is there to answer one - so a file picker answers as if cancelled, the properties sheet, the disc burner
and the share sheet are not shown, and a dragged tile is not handed to the system's drag. What Windows asks itself
while work waits on it - the shell's confirmation, or a file held open by another program - reaches the agent as a
dialog to answer ([section 4](#4-long-work-waiting-and-dialogs)). Without `launch` it opens no other program,
folder or web page, whatever asks, and the log says what was not opened; without `network` it sends no crash
report, even if its Options page asks for them.

## 3. The window

The tools that need the window - the library's, the window's and the face tools, `window` and `debug_action` -
make it and load the index when the first of them is called; the others do not. Before the window is made, as
after, the session is in the user's language: the words its tools answer with, and the names they make. A window out
of sight is drawn by the software renderer and plays nothing aloud. `window` sizes it; screenshots and recordings are
made at its size.

A recording films the window as the screen shows it, so it needs `-mcp-ui:visible`. While it records, the window
is held above the others; keep the screen unlocked. On Linux there is no desktop to ask for what the screen shows,
so a recording is the window's own pixels, as its software renderer draws them: a menu or a bubble, which is a
window of its own there, is not in it, the system's pointer is drawn as an arrow whatever its shape, and the window
is not held above the others. A script's pointer and clicks are drawn in on both.

## 4. Long work, waiting and dialogs

Long work - a render, the test suite, a tutorial, a command - runs as a job, and a dialog or a menu that opens
interrupts the call waiting on it, as libdesktop's agent mode
[says](https://github.com/ZacWalk/libdesktop/blob/main/docs/mcp.md#long-work-waiting-and-dialogs). A render that
`job_cancel` stops leaves no movie behind. Work that holds the window while it runs is waited out - a rating
written, a batch's progress, an edit being saved - and work that ends with files it could not change leaves its
report of them waiting on Close, which is a dialog like any other. A dialog's `rows` are the list a search fills
in it: Copy to folder's folders, and the people naming a face offers.

A dialog the system shows itself while work waits on it - Windows does; on Linux the system puts up none - is
listed last, as the one in front, and marked `system`: its title, text and buttons are read as a screen reader
reads them, and it has no fields or check boxes to set. Diffractor asks what it can before calling the system
([design](design.md#metadata-editing-and-files)), but Windows still asks where only it knows, as when another
program holds a file open or a delete cannot use the Recycle Bin after all. A call waiting on the work is answered
with it, `ui_state` counts it among what is busy, and `dialog_respond` presses its buttons by their text or cancels
it.

`wait_until_idle` waits until the index has loaded and nothing is scanning, searching, indexing, making
thumbnails, loading media - from when the window asks for it until it has it - acting out steps, running a task,
working out a task's review or showing work under way; a dialog Windows shows ends the wait at once, since nothing
settles until it is answered. Call it before a screenshot, or after starting work whose effects are to be read.

## 5. The tools

Diffractor offers libdesktop's [tools](https://github.com/ZacWalk/libdesktop/blob/main/docs/mcp.md#the-tools)
and its own:

| Area | Tools |
|------|-------|
| The library | `search` (the address box's language, without changing the window: each file's dates and rating, the set of copies it belongs to, and its metadata where asked, in order of path, of when each was taken or of its set of copies), `item_info` (what Diffractor reads from one file: from the index once it has read the file, otherwise from the file itself), `location_suggest` (section 6) |
| The window | `navigate` (a folder or a search, as the address box opens it), `select` (by file name, or by full path where a search across folders shows two of a name), `ui_input` (a tutorial script's steps) |
| Tasks | `task_state`, `task_set` (section 6) |
| Import | `import_files` (section 6) |
| Faces | `faces_state`, `faces_select`, `faces_data` |
| Pictures | `record_start`, `record_mark`, `record_stop`, `tutorial_run` |
| Movie | `movie_check`, `movie_render` |
| The developer's | `run_tests`, `validate_translations`, `generate_docs`, `duplicate_report`, and in a Debug build `debug_action` |

Each tool's description and input schema, from `tools/list`, are its reference. Paths are full paths. Of
libdesktop's tools, `status` adds the profile, the cache folder, the collection and how the index stands;
`diagnostics` the index's counts and timings and the session's queries, database, files and thumbnails; `ui_state`,
`command_run` and the tools that act the view, the search, how many items it finds and shows, the first of them
and of the selection, and the media shown - where it is, whether it plays, and the parts of a video where faces the
search found it by are seen; and `help` the topics `search`, `dfv` and `dft`.

`ui_input` acts out steps in the window as a user would, in a tutorial script's scene language: `point tile
'IMG_1.jpg'`, `click`, `double-click`, `right-click`, `drag at 0.5 0.5`, `wheel down 3`, `type 'beach'`,
`text 'a caption'`, `key escape`, `command view_fullscreen`. The pointer and keys are given to the window as its
own input, so they reach what a user's would, and the pointer it draws shows where, in a recording too; the user's
own pointer and keyboard are not used. Each call starts with the pointer hidden, so a click follows a point in the
same call. A dialog or menu that opens ends the steps.

`ui_controls` lists the bars' buttons, boxes and sliders - the address box is `title/edit/address`, and the
filter, the item size, the people filter and the face size are called so - the logo, which opens the help, the
view's regions - `sidebar`, `view`, `listing`, `media` and the task's `panel` - with their links and parts, the view
itself and the strip, then the dialog in front and the open menu's rows: `status/button/Rotate clockwise`,
`panel/edit/Folder`, `menu/item/Sort by > Name`. A key `ui_act` presses on a part is pressed with the keyboard on
that part, as Tab takes it there, and `view/content/…` takes it to the view. `coverage` counts what has been
exercised, so a sweep that presses every button knows what it has missed; [sweep_mcp.py](../tools/sweep_mcp.py) is
one ([testing](testing.md#the-sweep)).

The face tools work [faces](faces.md) as a user does. `faces_state` says whether face search is on, for photos
and for videos, and how far it has read - the files that could not be read and those waiting for their drive
included - how many faces it found, with those hidden and those marked not faces counted apart, how the face book
is kept (`keeping`, [faces](faces.md#64-the-face-database)), and its people and marks.
With Faces open it lists the People rows, Unknown and Hidden among them, the folder Unknown is limited to
(`scope`, null for all of it: [faces](faces.md#96-a-folders-faces)), and a page of faces under their
headings, with each heading's **Name all**, **Hide all**, **Confirm all** or **Mark all as not faces**, each face's
evidence, quality, whether it is hidden, marked not a face (`not_a_face`) or probably not one
(`probably_not_a_face`), selection and screen position, a suggestion's three shortcuts and where each is for
`ui_input` to press, a video face's `time` in seconds, and the command target and which commands can run; `wait_s`
waits for recognition and the view to settle. With a picture or video open it lists that item's faces instead: whom each is, whether only
suggested, the person's confirmed pictures and suggested faces, and where it is as fractions of the window - its
centre `at` and its outline `box`, under which its buttons are drawn once the pointer is on it - and for a video
the `time` of its frame, whether the video is paused there (`on_frame`, without which the face is not drawn), and
the stretches it is `seen` in. With a video open, `ui_state`'s `media` says where it is, whether it plays, and the
stretches its scrubber marks for the faces a search found it by (`found`). The popup that asks whom faces are
lists the likeliest people first, the likeliest chosen, as its `rows`, and its search box is named by its title.
`faces_select` selects People rows by key or title (`people`) or index (`rows`), then faces on that page
(`cells`). `faces_data`, which needs `write`, saves the face book to a CSV file or reads one into it, as Export
and Import face data do without their file pickers. Face search is turned on as a user does: `ui_act` on the
Faces view's `panel/check/Scan for faces in photos` or `panel/check/Scan for faces in videos`, then
`dialog_respond`.

## 6. Tasks

The task views - Sync, Import, Locate, Tags, Rename, Convert, Metadata and Adjust Date, and Edit, Movie and
Options - each show a panel of settings beside their work. `command_run` opens one by its command:
`tool_sync`, `tool_import`, `tool_locate`, `tool_tag`, `tool_rename`, `tool_convert`, `tool_edit_metadata`,
`tool_adjust_date`, `tool_edit`, `tool_movie` or `options`; a task that works on the selection works on what
`select` chose.

`task_state` reads the task shown: its commands and whether each can run now, its status line and progress, and
its panel's text, check boxes and fields. A field is named by its own label, or else by the heading or check box
just before it; a date field holds `yyyy-mm-dd hh:mm:ss`. `task_set` fills the panel in as a user would - check
boxes and radio buttons by their text first, which can show or enable the fields beneath them, then those fields
by their name - and changes no files. Convert and Rename work their review out again as their settings or the
selection change; `task_set`, `select` and `command_run` answer once it is worked out - or, after a few seconds,
with it still to come, which `wait_until_idle` waits for.

A task reviewed before it runs plans with its Analyze command and shows the plan as rows - for Sync, the action,
local and remote file of each - which `task_state` names a page at a time, narrowed to the rows with a cell
holding `contains`, or holding it in one `column`. Its Run command, which needs `write`, does what the plan says,
and the rows then say what it did to each. A session without `write` can open, fill in, analyze and review every
task, and run none.

`import_files`, which needs `write`, imports a folder as Import's Analyze and Run would, without the window and
from the command line too (section 10), by the rules [design](design.md#guided-operations) gives such an import: into
Import's destination and folder structure, moved or copied as its Move says and named as its collision setting says,
unless the call gives its own `destination`, `structure`, `move` or `collision`. It answers with how many files it
imported and into which folders, how many it left as imported before or as at the destination already, and each file
that failed or folder it could not list, with why; where it copied nothing, it says why not.

Locate proposes, for the items selected, the place of the item with one that the window shows taken nearest in
time to the last of them. `location_suggest` finds where that applies across a search: of the photos and videos it
finds that say when they were taken but not where, those taken within `max_gap_minutes` (15 by default) of an
item with a place, grouped by the one taken nearest each - with its path, coordinates and place - and a search for
the days they were taken on, which shows them together. A group is placed by navigating to its search, selecting
its items by path and running `tool_locate`, whose proposal `task_state` shows in the status line, then
`locate_run`. Locate's own review of the selection's groups, behind its panel's link Places from nearby photos
([locations](locations.md#places-from-nearby-photos)), names each group's check box by its place and when its
photo with one was taken, for `task_set` to tick; `locate_run` then places the ticked groups as one change, and
`locate_undo`, which also needs `write`, takes those places out again.

## 7. Tutorial videos

A tutorial script (`.dft`) sets a scene, then plays beats: a line of narration each, and the steps shown while it
is spoken. A beat lasts as long as `narration/<script>/<beat>.timing`, beside the script, says its narration takes,
or as long as its text is guessed to take where there is no such file. `tutorial_run` plays a script given by its
path or its text. With `record`, it films the window to that MP4 and writes where each beat starts beside it, one
`<seconds><TAB><id>` a line in `<movie>.markers.txt`, for the narration to be laid under the film; without, it
rehearses, naming each beat as it starts, as progress too. A step that finds nothing to act on is counted and
named in the answer. A dialog or menu that opens is waited out, for a script cannot answer one, and the player
says so.

`record_start`, `record_mark` and `record_stop` film the window for any other purpose, at 30 frames a
second - a rate Movie renders at, so a recording joins a movie with no frame repeated or dropped unevenly - and
`record_mark`'s names are written to the markers file in the same way. Windows writes the film as H.264 through
Media Foundation, and Linux as AV1 with FFmpeg's own encoder, both in an MP4 ([movie](movie.md#7-rendering)).

A tutorial made with a collection of its own is the same on every machine: `-collection:<folder>` with the
pictures it shows, and `-profile:<folder>` for its settings.

## 8. Screenshots

`screenshot` is libdesktop's
([screenshots](https://github.com/ZacWalk/libdesktop/blob/main/docs/mcp.md#screenshots)); Diffractor saves one as
JPEG, WebP, JPEG XL or AVIF as well as PNG, by the path's extension, with libfiles' encoders. Pictures for the
documentation take a session with `-mcp-allow:capture` - and `write`, for `ui_input` - a collection and profile of
its own, `window` to set the size, then `navigate`, `select`, `command_run` and `ui_input` to set the scene;
libdesktop's `mcp_client.py` saves them compressed. The README's `screenshot.webp` is one, of the sample collection
in `C:\diffractor\collection` with a copy of its profile:

```powershell
Copy-Item C:\diffractor\Profile C:\Temp\diffractor-shot -Recurse
python ..\libdesktop\tools\mcp_client.py --exe .\exe\diffractor64.exe --allow write,capture --size 1415x874 `
  --args "/profile:C:\Temp\diffractor-shot" "/collection:C:\diffractor\collection" --call wait_until_idle timeout_s=120 `
  --call navigate "to=C:\diffractor\collection" --call wait_until_idle `
  --call select "names=2021-01-05 18.45.43.jpg" --call wait_until_idle --call screenshot path=screenshot.webp
```

## 9. Testing and diagnostics

`run_tests` runs the test suite, or the tests a filter names, in a copy of the program, and answers with how
many passed and why each failure failed, its progress counted as each test reports; `validate_translations`
checks the catalogs. `diagnostics` and `log_read` say what Diffractor is doing and what it costs: ask before and
after an action to see what changed. The suite and its taxonomy are [testing](testing.md)'s.

`.\dd.ps1 test` drives sessions end to end with [test_mcp_session.py](../tools/test_mcp_session.py), each in a
profile and collection of its own. The first, which may capture, covers both handshakes, the tools withheld, a
Movie project checked without a window, the window made out of sight by a search, its controls listed and a menu
opened, read and cancelled, a screenshot and the paints `diagnostics` counts, task panels filled in - fields a check
box shows or enables among them - analyzed and refused a run, a place suggested and proposed by Locate, and the end
of input ending the session.
The second, which may write, types a search into the address box as a user does, finds the window busy while a
large photo is read and decoded, reads back from the file what Convert has just written, imports a folder twice,
taking nothing the second time, and on Windows meets the dialog Windows shows when Delete finds a file another program
holds open: listed with the dialogs, ending a wait at once, and cancelled, the file kept. A third, over
libfacedetection's sample photographs where a build has fetched them, turns face search on, names individual faces,
reviews suggestions and exclusions, hides and reveals a face - by command, and by H given to the view - undoes a
placement, presses a panel button scrolled out of sight, and exports the face book for a fourth session, in a profile
of its own, to import. One in a French profile imports a folder without making its window, and names the folders it
makes in French, as the window would.

The [MCP sweep](testing.md#the-sweep), run separately, reports which commands and controls it exercised and why
others were skipped, where the session test checks specific outcomes.

## 10. A single call from the command line

`-tool:<name> name=value ...` calls one tool once, without a session, and exits, as libdesktop's agent mode
[says](https://github.com/ZacWalk/libdesktop/blob/main/docs/mcp.md#a-single-call-from-the-command-line): its
result on stdout, what it reports on stderr, and an exit code of 0 for a result, 1 for the tool's error and 2 for a
call that could not be made. The tools that need the window need a session.

```powershell
& .\exe\diffractor64.exe -tool:movie_check projects=D:\Projects 2>&1 | Out-Host
& .\exe\diffractor64.exe -tool:movie_render "projects=D:\My Projects\trip.dfv" output=D:\Movies 2>&1 | Out-Host
& .\exe\diffractor64.exe -tool:import_files source=E:\DCIM destination=D:\Photos 2>&1 | Out-Host
```

Piping into `Out-Host` makes PowerShell wait for this GUI-subsystem executable and show what it writes.
`import_files` reads the profile's Import settings and language, as the window starts with them, and keeps the
import history in the profile's index database; the [README](../README.md#command-line) has it run by Task Scheduler.

## Where this lives

- [app_mcp.h](../src/app_mcp.h) and [app_mcp.cpp](../src/app_mcp.cpp): what Diffractor tells libdesktop's agent
  host - its guidance and help topics, its window and index made when a tool needs them, each command's tier,
  what keeps it busy, what status and diagnostics add, what its bars and views offer `ui_controls`, its own
  elements and dialogs, and the picture types a screenshot is saved as.
- [app_mcp_tools.cpp](../src/app_mcp_tools.cpp): the Movie, import, developer's and library tools, and the `agent`
  queue long work runs on; `location_suggest` groups what `index_state::dated_locations` and `suggest_locations` in
  [model_index_summary.cpp](../src/model_index_summary.cpp) answer. [app_mcp_ui.cpp](../src/app_mcp_ui.cpp):
  navigation and selection, `ui_input` and tutorials, task views and recordings.
  [app_mcp_faces.cpp](../src/app_mcp_faces.cpp): `faces_state`, `faces_select` and `faces_data`.
- [app.cpp](../src/app.cpp): the switches, read into [app_command_line.h](../src/app_command_line.h); the
  session made in `parse_command_line`, its window in `start_window`, and the run settings a session applies.
  [app_settings.cpp](../src/app_settings.cpp): `-profile`, which keeps the settings in its folder; libdesktop keeps
  what a session changes to itself.
- [app_tutorial.h](../src/app_tutorial.h) and [app_tutorial.cpp](../src/app_tutorial.cpp): tutorial scripts and
  the player that acts them and `ui_input`'s steps out; [app_record.h](../src/app_record.h) and
  [app_record.cpp](../src/app_record.cpp): the recorder's request, the pointer, click ring and markers a script
  makes the same on both platforms, and the recorder of a window's own pixels;
  [platform_win_record.cpp](../src/platform_win_record.cpp) and
  [platform_linux_app.cpp](../src/platform_linux_app.cpp): capturing the window, on Windows and on Linux.
- [app_movie_batch.cpp](../src/app_movie_batch.cpp), [app_dup_report.cpp](../src/app_dup_report.cpp) and
  [app_gen_docs.cpp](../src/app_gen_docs.cpp): the work the Movie and developer's tools run.
  [app_import_batch.cpp](../src/app_import_batch.cpp): the import `import_files` runs, with Import's own analysis and
  copy, and the history it shares with the window's Import, `import_history` in [model_db.cpp](../src/model_db.cpp).
  [app_commands.cpp](../src/app_commands.cpp): every command's name. [ui_dialog.h](../src/ui_dialog.h): the
  dialogs showing, which the host describes and answers.
- libdesktop's [ui/agent.h](https://github.com/ZacWalk/libdesktop/blob/main/include/libdesktop/ui/agent.h): the
  host - the session's options and tiers, its jobs, the tools any window answers and `-tool:` - over
  [core/mcp.h](https://github.com/ZacWalk/libdesktop/blob/main/include/libdesktop/core/mcp.h), the protocol, served
  on stdin and stdout from `platform::run`; its system prompts read and answer the dialogs Windows shows itself.
- Tests: [test_app.cpp](../src/test_app.cpp) for the dialogs a session waits out, its settings, the commands'
  names and the Movie report; [test_util.cpp](../src/test_util.cpp) for the switches; and
  [test_mcp_session.py](../tools/test_mcp_session.py) for a session end to end.
