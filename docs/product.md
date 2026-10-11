# Diffractor product design

This document owns durable user concepts and observable behavior; the subject documents ([collections](collections.md),
[faces](faces.md), [locations](locations.md), [movie](movie.md), [metadata](metadata.md), [file I/O](file-io.md),
[selection controls](selection-controls.md), [zoom](zoom.md) and [agent mode](mcp.md)) own their details,
[design](design.md) owns the code's design, and GitHub owns plans and issue status.

## Primary Design Drivers

1. **Fast, lightweight performance.** Start and respond quickly, scale to large collections, work
   progressively, and bound CPU, memory, storage, and network use.
2. **A clear user mental model.** Make scope, contents, command target, effect, and recovery
   predictable. Hidden targets and silent state changes are defects.

Neither overrides the other: performance changes preserve behavior, and clearer workflows must not
introduce avoidable blocking or unbounded work.

## Product Promise

Diffractor is a private organizer for photos, video, and audio on storage the user controls, released for
Windows, with a [Linux](linux.md) beta as a Flatpak and a Debian package. It finds, views, compares,
describes, edits, and manages media without making its rebuildable index the authority for user files or
metadata.

## User Mental Model

Every user-visible interaction states four facts:

| Field | Meaning |
| --- | --- |
| Scope | Where the items come from: the indexed collection, a folder, a folder with its subfolders, a folder outside the collection, or a search |
| Contents | Query, filters, grouping, sorting, and visible/hidden counts |
| Target | What a command acts on: the focused item, the one displayed item, the complete visibly selected set, or the visible items; Options, predictions and sidebar rows have none |
| Effect | Action, affected count, destination/collisions, retained originals, and recovery |

A behavior holds for every scope only when it is provably the same in each.

The target is always visible. Focus is the keyboard cursor and range anchor; selection is the complete
batch target; a displayed or pinned item does not silently enlarge it.

### Command Availability

A command is offered when its effect is visible on the current surface and its target qualifies. An ineligible command
keeps a concrete disabled reason, which a toolbar button's bubble shows; a menu dims it and shows the reason in a bubble
once the pointer rests on it, and a submenu reflects its entries. A platform capability that does not exist is absent,
not disabled.

Commands affecting list contents or presentation belong to Items, those affecting rendered media to Items
and Fullscreen, and task commands to their task view. Keyboard, toolbar, menu, context-menu and
accessibility entry points share one eligibility, target, confirmation and effect.

A right-click opens a menu about what is under the pointer, as the view names it. The view supplies the commands
in order; the menu uses their current availability, icons and check marks.

- In Items, an item offers the items' menu, a folder first **Review faces here** ([faces](faces.md#96-a-folders-faces)).
  The listing away from its items - between them, on a group's title or the scroll bar - offers Paste and New
  folder, then, listing one folder, Review faces here, then where to go, what to select, how it groups and
  shows, and Refresh, and nothing acting on a selection the pointer is not on.
- The media pane's picture offers the media menu; the details beside it offer the item's metadata, to edit
  or list in full, its grade and its file, not playing or zooming.
- A sidebar row offers what a click does and, for a folder or a drive, review its faces, show it in the file
  browser, copy its path or show its properties; then the sidebar's own commands, Customise among them, and
  the window's. Elsewhere on the sidebar offers just those.
- The media view and Movie's timeline have menus of their own; every other view, Movie away from its
  timeline included, offers its status bar's commands, then Close.
- The frame offers its own menu on the title and status bars, the splitter between Items' panes, and beyond
  the view; the panel beside a view and the strip under it offer none beyond their controls' own.

Items remembers the preview split as a share of the available width. The sidebar remembers its width, capped
at a third of the window, with a 64-DIP minimum. Escape during either drag restores its starting position.

The title bar's left-panel icon shows or hides the sidebar. The ellipsis opens the main menu.
The sidebar separates groups with a wider gap than the space below each muted, left-aligned title.
Press the title or its chevron to fold or unfold Favorite Searches, Drives, Ratings, Labels, Tags or the optional
Artists, Albums, Genres and TV shows. Each keeps its state through refreshes until the sidebar is reset. The gear
opens sidebar options. The star beside Tags switches between favorites and all tags; the pencil edits favorites. Both work with Tags folded. People appear
only in the [face strip](faces.md#94-the-sidebars-faces). Rating bars compare counts with the most common star
rating. Hover a row for a breakdown by type, with counts and sizes in separate columns.

The Items sidebar, Items preview, Faces People list and the tables in Batch, Import, Sync, Tags and Tag Review
each use one vertical rail. Drag the three dots in the top 40% to resize the pane or the thumb in the bottom
60% to scroll it. If the contents fit, the entire rail resizes the pane. The gallery scrolls separately on the far right.

The Items and media menus open with a row of named icon buttons for the commonest commands on their target
- Cut, Copy, Rename and Delete, and Paste in Items; Paste and New folder on the listing's menu - which are
not listed again below.

### Links, Buttons And Hints

In a dialog or a view's panel, a link goes somewhere - a folder, a person's pictures, another settings page,
help - and a button does something - apply tags, hide every face under a heading, delete face data, dismiss
the dialog. Choose by effect, not importance: a secondary action is still a button, and a destination in
running text still a link. Label each with its destination or action.

A hover bubble explains the control under the pointer; it is not another place to press it. It reads from the heading
through the facts to the hint, explanations sharing a left edge, though a preview image may be centred and numeric
columns right-aligned. The key or gesture hint comes last, in the theme's hint blue, without an underline; warnings and
reasons a command cannot run are explanation, not hints. A sidebar button shows its toolbar counterpart's shortcut; a
face thumbnail or map location that opens a narrower search does not borrow the view's shortcut.

A dialog's decision goes at its foot, after the fields and any warning, not among the choices in its body;
the same decision keeps the same order across views, and its buttons stay in reach when the body scrolls.
Diffractor's dialogs use an inset icon-only **Close** instead of a system title bar. Every drawn dialog
puts its title at the top left and that Close at the top right. Drag unoccupied background to move the
dialog; controls, editors, and lists keep their pointer actions. That caption Close dismisses without
choosing a footer action or cancelling background work. A labelled acknowledgement such as **Close** is
a footer decision, with the same result as Enter; a one-button message centres it there. Menus and system
pickers are unchanged.

A task panel identifies the target before its settings, and its status bar holds the task's main command. A
bar short of room prefers whole controls and a More menu to clipped icons.

While a task analyzes or runs, its status bar says which, with a progress bar and the count done of the total once
the total is known. A review list with no rows yet says the same in place of its empty message.

### Keyboard

F4 opens Explore and Shift+F4 shows or hides the sidebar; F6 opens Options; F8 opens Faces and Ctrl+F8 Convert or
Resize; F11 is Fullscreen, and Shift+F11 [Show on another screen](#another-screen) where there is another monitor;
Ctrl+F2 names the one face of the picture or video shown or selected ([faces](faces.md#93-faces-on-a-picture)). A
shortcut is available exactly when its command is. Ctrl+F4 closes the current view, respecting its unsaved changes, or
leaves Fullscreen; in windowed Items it does nothing. F1 is About Diffractor, and Ctrl+F1 the keyboard reference.
Keyboard shortcuts opens on Basics. Choose a category on the left or search all categories by action or key.
Clearing the search restores the category. Copy all shortcuts copies the complete reference, not just the matches.
About puts release notes beside the version and build, then links to documentation, shortcuts and help. Sending
diagnostic logs and donating are separate actions below the links.

Enter opens a selected folder or takes a selection of photos, videos or sounds into Fullscreen. There it
advances to the next listed item when the selection is all media. Enter opens the Open with chooser for
other file selections, but does nothing with a folder selected alongside other items. With no selection,
Enter selects the next item for preview only. Press Enter again to act on it.

Space plays or pauses the video or sound shown, or stops a running slideshow. It does not advance a still photo.
Shift+Space toggles Slideshow. The , and . keys under < and > jump back and on through it by Playback's step, five
seconds unless Options sets another, leaving it playing or paused as it was. Where it cannot seek they do nothing, and
text being typed keeps them.

Tab moves the keyboard round the window, and Shift+Tab back, in reading order: the title bar's controls;
Items' sidebar; the view's own content; the links of Items' listing - headers, group titles and footer;
the media pane, or the panels over a full-screen picture; the selector strip; each control and link of a
task's panel; then the status bar's controls. A toolbar, a radio group and a group of drawn parts - the
sidebar's rows within each expanded section and calendar months, the media pane's links and buttons, a rating's stars - are one stop
each, whose parts the arrows move through: Left and Right in order, Up and Down to the nearest row, Home
and End to either end. Enter or Space presses what the keyboard is on, as a click does, and a ring shows
where it is wherever nothing else does. Tab into an edit selects its text, so typing replaces it.

Lists, grids and strips - Items, a task's review, Faces' people and faces, the selector strip and Movie's
timeline - share their keys: the arrows move the cursor, Page Up and Page Down by what shows, Home and End
to either end; the cursor selects what it reaches, Shift extends from the anchor, Ctrl+Shift adds the run,
Ctrl moves the cursor alone, and Ctrl+Space toggles the entry under it (Space in Faces, which plays
nothing). In a task's review the ring goes round the cursor's row. The strip picks on Enter or Space,
since what it picks is the task's target. In Items the cursor is the focused item, Page Up and Page Down go
to the previous or next group, and Z toggles zoom mode; the media view steps through the items, Ctrl
toggling each one it reaches.

A focused control keeps its own keys: Enter presses a button, Space works any control, and the arrows move
along a toolbar, slider or radio group. Enter elsewhere in a task view runs the task. Escape unwinds one
layer at a time. A menu, dialog, or control can take it first; otherwise the title bar, status bar, sidebar
and strip return focus to the main view. In a task, Escape ends a temporary interaction such as Edit's
Preview before asking to leave the task, even from a text field. The title bar pairs the logo with the
task name rather than repeating the application name. In Items and Fullscreen Escape stops the C64 or slideshow, leaves
zoom mode, then leaves Fullscreen, as applicable. Escape does not quit the application from idle Items.
Apps and Shift+F10 open, beside what has the keyboard, the menu a right-click there opens.

Tab passes over what is only pointed into - a picture, a seek bar, the sidebar's type pie and map, Explore's globe;
pictures zoom and media plays by keys of their own. A zoomed or compared picture has the keyboard alone. A pointer press
takes the keyboard off a drawn part, but a press on the strip or a toolbar leaves it where it was. A group rebuilt under
the keyboard - the sidebar counting again - keeps it on the nearest part; a part its own press removes hands the
keyboard back to the view.

## Vocabulary

- **Scope** supplies candidate items; a **query** narrows them; filters determine **visible items**.
- **Focus** is navigation state; **selection** is the complete visible batch target.
- **Pin** visibly holds one selected item while focus moves for comparison.
- **Preview** is non-committing presentation; **Analyze** computes a plan; **Run** executes the
  validated reviewed plan.
- **Presence** compares one file with collection membership and likely copies.
- **Relation** says why another collection item is connected: copy, film, album, series, capture time,
  or capture place.

### Naming Views, Modes, And Presentation Choices

Top-level views are Items, Fullscreen, Edit, Movie mixer, Tags, Locate, Rename, Convert, Metadata,
Date, Import, Sync, Explore, Faces, and Options. “Media view” names the internal Fullscreen renderer, not
another user view.

The user-entered modes are zoom mode and a running Slideshow. Inspect zoom is a gesture, not a mode.
Grouping, sorting, density, verbose metadata, and navigator display are presentation choices.
Singular, Comparison, and Selection summary are panel forms selected by the current selection.

## Application Structure

Items is the windowed browser: compact rows of grouped thumbnails or details, optional media/metadata preview, and
independent list/preview scrolling. Picture names overlay thumbnails on hover, selection, or keyboard focus; tiles
without picture dimensions always show their names. A tile with no picture to show - a folder, or a file whose
thumbnail can't be made - shows its file-type icon; one still loading stays plain. Fullscreen reuses the same logical scope, query, filters,
grouping, sorting, focus, selection, and media state. F11 and Ctrl+Shift+Space toggle Fullscreen, and Escape
leaves it after temporary interactions, including in document, hex and archive previews. Leaving it restores
Items without rebuilding the browsing context.
Entering with nothing selected temporarily selects the next item; leaving clears that selection if the
item is still selected alone. Two comparable pictures stay in comparison; a larger selection is shown as a collage.

Each gallery group has a padded title and a trailing button that switches between thumbnails and detail rows.
**K** shows Details for every group, or returns to thumbnails if all groups already show Details.
**Highlight large items in yellow** tints file names according to size within each group. The smallest files
keep their file-type colour, as do all files in a group of equal sizes.
Details shows each item's file-type icon, never a thumbnail. An item whose metadata has a title shows it above the
file name, in a row two lines high. The track column's heading is **#**, so that it takes no more room than its numbers;
a track tagged with a disc shows it first, as in 1:3, and the column sorts disc by disc.
Its column headings stay visible while scrolling through that group. Select a heading to cycle its sort between
the two directions and the default order, without changing other groups. Drag a Size, Dimensions, or Created
divider to change that group's column width; double-click it to fit the contents again.
The **Columns** button beside a Details group's title, or a right-click on its column headings, checks which of the
available columns to show. Name stays visible, as does the date that the items are grouped by. Diffractor remembers the
choice for each type of item across sessions, and **Reset columns** returns that group's types to their defaults:

| Type | Columns shown by default, where an item has a value |
| --- | --- |
| Folders | Name, Items, Size, Modified |
| Photos | Name, Label, Duplicates, Size, Dimensions, Created |
| Videos | Episode, Year, Name, Label, Duplicates, Duration, Size, Dimensions, Created |
| Audio | #, Name, Label, Duplicates, Duration, Size |
| Other files | Name, Label, Size, Modified |

A group of several types shows the columns of each. Sidecars counts the files that accompany each item.
With the gallery focused, F2 edits a single selected item's name in place or opens the pattern-based Rename view for
several selected items. Renaming a file in place keeps its original extension.
The Folders heading also offers New Folder and Show Items in Subfolders. A linked group title narrows the
current search to that heading's value; a folder path heading opens the folder directly.

Every windowed view sits between a shaded title bar and status bar, neither of which scrolls; Fullscreen, zoom
mode and inspect zoom hide both, and the sidebar with them ([zoom](zoom.md#magnified-states)). In Items the
title bar is the navigation bar, the address box between the history and folder buttons. Empty title-bar space
drags the window, while the address and buttons take clicks. As the window narrows the name gives its space
to the address first, leaving the logo. Update, Faces, Explore, the folder pair, favorite, refresh, forward,
parent and sidebar then give way in order. Back, address, the main menu and window buttons stay.
Other views use the title bar to name the view and put one Back-icon **Close** at the top right, beside
Maximize/Restore. The title gives way before the Close label when space is short. Close returns to
Items, with the view's normal confirmation for unsaved or running work. The window manager's close request
does the same; the application only exits from windowed Items. The status
bar states the view's status and ends, right-aligned, with the view's own commands: the item list's
controls in Items, a task's Analyze, Run and the like. Status buttons with text show their icon before the
label. In Items it starts under the sidebar with one
toolbar: where the computer has more than one monitor, [Show on another screen](#another-screen); the
Options cog, beside the collection overview Options opens on; Tools, Playback options and
[Recent changes](#recent-changes) as icons; then Open, followed by the selection's count and size, which
its bubble breaks down by type. Open, Tools and Playback drop down their usual menus. A short Items bar gives
up labels, totals and secondary shortcuts before Playback and the filter. Navigate also offers the media
filters. In tasks, commands give way from their leading end into a More
button, so the last - a task's Run, Save or Render - stays, and [Faces](faces.md#9-the-faces-view) keeps
its filter and, where it fits beside the primary action, its face-size slider. A running task shows progress, with Cancel
in place of its other commands; its panel and strip take no input meanwhile, nor Movie's timeline edits,
so the run works on what was reviewed.

Task views put their parameters beside the work surface and return to Items on Close; Fullscreen is
unavailable from them, since it would hide the task's target and controls. Edit, Locate, Tags and
Metadata can show a selector strip of only the items the task can act on. Edit's Save and open next and
Locate's Add location and open next step through the strip's items, never to one it leaves out, and the
strip scrolls to show where they land; when its set shrinks - Locate, showing only items with no
location, hides each one it places - the current item keeps its place on screen. Locate's Places from
nearby photos takes the selection as it opens and reviews it in groups
([locations](locations.md#places-from-nearby-photos)), so the strip goes while the review shows.

Edit opens the selected file, even if Items has not yet refreshed its preview after the selection changes.

A blue line on a scroll bar marks each selected item - on the strip's, Items' and Movie's timeline's -
where the thumb's centre is while that item is mid-view, so a mark is under the thumb just while its
item shows; pressing the strip's bar at a mark brings its item into the strip. Items' and Faces' scroll
bars are banded by group, each band named after its group where it is tall enough: a name wraps onto
more lines where its band has the height, and otherwise ends in an ellipsis. Items' scroll bar is a
minimap - a guide to the list rather than a picture of it: the list drawn at one scale on a bar a
twentieth as wide as the list, from room for a band's name to 48 points - wider only where thumbnails
sit so many abreast that each would have fewer than two pixels - so a short list's map ends short of the
bar's foot. Each item is a grey block where it lies, a pixel clear of the next; a line crosses where each
group's title starts it - fainter where the group shares its band's name - each band's name is centred on
a faint dark band across the map where it starts, and a framed window over the part of the list in sight
replaces the thumb. Hovering over a band names the group and shows a representative thumbnail, up to
80 points across or tall, when one is available. The group name appears even if the thumbnail is still
loading. Pressing the map scrolls there, as on any bar.
The selector strip maps each thumbnail to one pixel on its track, nearby thumbnails sharing a pixel when
the map cannot separate them. The window resizes from a narrow, invisible band at the edge; the scroll
track remains grabbable inside it.

Drag the divider beside the tools to change their width. Each task view remembers its own width across
sessions. A narrow window can temporarily limit it. The controls start at the top and scroll when needed.
The shaded header puts a large icon beside the heading and the explanation across the width below it.
The selection or source follows, then the settings. Rename puts its template and collision choice before its
examples, so a repeated task does not start with a page of help. Options heads each section the same
way, with titles for the groups within it. Tags offers every favourite tag, on as many rows as they take,
its panel scrolling to reach them. Metadata summarizes the selected edit targets before the fields,
which sit in panels that wrap into as many columns as the available width allows.

The item list owns its filters, recursion, grouping, sorting, density and size controls. The filter box,
thumbnail size, media type filters, recursion, totals and grouping sit in the status bar, in reach
however far the list scrolls. Thumbnails resize as you drag the slider, without reloading the list.
Media type buttons count the unfiltered results and show which filters are active;
the totals to their right count only what is displayed. Above the results, a count says how many items the filters
hide. **Clear filters** clears both text and media types without changing the search. When filters hide every result,
the count and link sit under **No visible items** in the empty pane. If a search for a qualified place such as
Portland, Oregon finds nothing, **Search all places named Portland** keeps the other search terms.
Only copies elsewhere and their **Show all**
link sit below the list. The final status bar button names the current grouping and opens
the Group/Sort menu. Density is chosen per group. Optional query-specific rows head the results and only
navigate or present: they change no grouping, sorting, focus or selection. The first of them, when there
is one, says how a search was answered or that the collection is being read
([navigation and search](#navigation-and-search)). A captured control keeps its value and position while its
result refresh is in flight.

Name sorts from A to Z and size largest first unless Show names from Z to A or Show smallest items first
is ticked, in the grouping menu or Options: each sort keeps its own direction, as dates keep theirs in
Show newest items first. A direction orders the items within each group, the groups keeping their order,
and a related search and a shuffle keep their own. Size groups, and the items in them, follow the size
direction, as date and year groups follow the date direction. The end of the listing offers the other
direction of the sort chosen, the date direction where the groups are dates or years, and the size
direction where they are sizes. Grouping by Year, Artist or Genre, beside Album/Show, reads what each file
states - its Year, its artist or else its album's artist, its genre - and items stating none fall under
Unspecified; within a group an album plays through in disc and track order. A title naming several
artists or genres links to each, and Year's groups follow the date direction. A collection folder some of
whose items have copies in other folders ends its listing saying how many, with Show all, which opens the
copy sets of the folder and the folders within it whole; the line waits until the collection has been
read.

Thumbnail rows share a height and preserve each image's aspect; a short trailing row stays short rather
than cropping images to fill the width. Relayout preserves the focused visible item, or the content
nearest the viewport centre. Saved playback progress is not drawn over thumbnails; playback resumes from
it and its transport shows it.

The selection panel and responsive behavior are owned by [selection-controls.md](selection-controls.md).
Wheel and pinch routing are owned by [zoom.md](zoom.md#input).

## Options

The **Language** menu offers English and the translations installed when Diffractor starts. If a translation
cannot be loaded, the current language stays in use.

Options is one page holding every setting the user can change. Each section has a full-width header with
a blue icon, its name and a short description. Ordinary dividers stay neutral; orange marks actions that
need extra attention, such as deleting face data.

1. **Your collection**: built-in and custom folders, library types and subfolders, index maintenance, and Faces.
2. **Viewing and playback**: display and navigation, sort order, audio output, the other screen, subtitle mode
   and language, and On this day filters. A disconnected device stays selected until you choose another.
3. **Sidebar**: what it shows, and the favorite searches and tags it lists.
4. **Editing and saving**: the confirmations before a change, backup copies, and the quality files are
   saved at.
5. **General**: application preferences, updates and crash reports, and advanced rendering and diagnostic settings.

It scrolls as one centered page. Cards stack independently in two columns, with more room for folder
paths, favorite searches, playback and save quality. General fits up to three equal columns. Columns
wrap below one another as the window narrows. The page sits between a title bar with Close and
a status bar ending with Help, Cancel, and Save options and close. One command, Options (the cog, F6),
opens it at the top from the Options menu, the sidebar's context menu, the cog starting Items' status
bar and the sidebar's collection overview; only the sidebar's Customise sidebar link opens it at its
Sidebar section.

Checks start at the left of each form and long captions wrap beside the check. Other folders, Favorite
Searches and Favorite Tags have full-width multiline editors. Enter one folder or search per line;
separate tags with spaces and quote a tag containing spaces.

**Leave out of On this day** hides items from the anniversary view when they are in a listed folder
or its subfolders, or name a listed person. Enter one folder or person per line in the respective boxes.
These filters do not change the collection, delete files or restrict searches you type.

The Sidebar section writes the favorite searches a line each: the title in square brackets, then the search
or folder in round ones, as `[Christmas](original:dec-25)`. A line of `#` and a space, with words after it or
none, is a heading; a search or folder written alone is a favorite named after itself.

The same section turns on the sidebar's Artists, Albums, Genres and TV shows, which are off by default. Each lists
the collection's 200 commonest names in name order, and a name searches for its items. A section with no names is
left out.

The page edits a copy. Save options and close commits only what the page edits and returns to Items;
Cancel discards the copy. Close, Escape, closing Diffractor and opening another folder or search discard
it too when it holds no change - a change put back is none - and otherwise ask: save the changes, close
without them, or stay. Media playing when the page opened pauses while it shows and resumes after.
Type other collection folders one per line or use **Add folder** to append a folder without replacing
typed paths or exclusions. Under **What each folder holds**, each path has its own line above its library
type and, for a collection root, a separate **Include subfolders** check. A folder appears as soon as it is
ticked or typed, before it is first read. **Read .nfo metadata** has a separate explanation that wraps.
Saving reads the collection again only when its folders, or what is set for any of them, changed. Index
maintenance acts at once, behind its own confirmation, since it acts on the index rather than on a setting.

On Windows, **Reuse existing window when opening files**, on by default and applied when saved, sends a
file opened from Explorer or the command line to the first eligible window of its profile, which opens
the file's folder, clears listing filters and the comparison pin, selects and previews the file in
Items, and comes forward; if that window closes, another takes its place within a few seconds. A window
refuses a file it could take only by interrupting - one showing a dialog, running a command or task, or
in Edit or Options with changes to ask about - and a refused or unanswered handoff opens a new window
instead. Requests arriving together open the latest file, not a combined selection. A launch without a
file, of a folder, with `-new-window`, headless, or with explicit startup overrides stays independent,
and Debug and Release windows are kept apart.

| Field | Options |
| --- | --- |
| Scope | Every scope: no scope narrows a setting |
| Contents | Application settings |
| Target | None: application settings |
| Effect | Saved settings; no files change. Recovery is opening Options again |

## Navigation And Search

The Items title bar groups history and folder navigation directly beside the address box, with the
favorite, destination and menu buttons on its other side. This group stays centered rather than growing
all the way to the edges of wide windows. The window buttons stay at the far right.
When space runs short, the destination buttons give way to the menu, then the leading group reduces
to Back; the full commands remain in the menu.

The address box accepts folders and indexed search terms for text, metadata, dates, locations, media
types, ratings, labels, tags, duplicates, comparisons, negation, and Boolean expressions. A query
written back to text quotes literal operands the tokenizer would otherwise read as syntax, and keeps a
numeric operand's predicate value rather than a rounded display label unless the property is bucketed.
An unavailable absolute path stays a folder scope and reaches the unavailable-location recovery dialog
rather than becoming a collection-wide text search. A server named alone, such as `\\server`, is a folder
scope too, opening on the shares it offers. One letter before a colon is a drive's, never a property's:
`c:\photos` is a folder, and `y:2020` is looked for as text.

A minus before a folder's path leaves that folder out instead of searching it, quoted or not and whether
or not the folder is there: `#beach -C:\photos\2020` lists what `#beach` lists but for the items directly
in 2020, and `-C:\photos\2020\**` leaves out everything under it too, which a search walking folders then
never reads; a file pattern, `-C:\photos\*.tmp`, leaves out the files it names. A wildcard is found wherever
its word is: `*` stands for any run of characters, and the rest is found inside a name, a text field or the
name of the place an item was taken as a plain word is, so `bea*` finds everything `beach` finds; a tag,
an artist or a number is matched whole and a person's name from the start of one of its words, as the word
matches them, while `person:Jane*` is matched against the whole name.

Editing the address selects it, so typing replaces it. Suggestions list as you type, and Up/Down highlight
one without replacing the draft. Enter or Tab opens the highlighted suggestion; a folder fills in instead
and lists what is inside it. With none highlighted, Enter opens what was typed and Tab moves on, as from any
field. Escape first closes the list, then restores the committed address. A refresh keeps the draft. Navigating to a different search, including
from the sidebar, replaces both the draft and the address Escape restores.

Each prediction shows how many items choosing it lists, and of two suggestions of one kind the one
finding more ranks higher. A suggestion drawn from the collection's own words, tags, places or
properties is not offered when it would find nothing. What was typed is always offered first, and recent
searches keep their order. A count of none, or one not ready in time, shows nothing; the list never
waits for a count.

After a search term, a space offers refinements drawn from the matching items - tags, media kinds,
ratings, labels, cameras, lenses and albums - which the next term's first letters narrow: `#holiday cam`
can offer `#holiday camera:"Canon EOS R5"` if that tag and camera occur together. Typing
a space after a term, rather than choosing the combination, lets another term follow.

`@` asks what kind of item to find. `@photo`, `@video`, `@audio`, `@archive` and `@commodore` (or
`@c64`) name a media type. `@raw`, `@hdr` (PQ, HLG, or a photo carrying a gain map), `@animated`,
`@transparent`, `@portrait`, `@landscape`, `@square`, `@wide` (shown at least twice as wide as tall,
declared a panorama or not) and `@slowmo` (100 frames a second or more) ask how a picture or video was
made, a shape being the picture as shown, turned by its orientation; `@panorama` asks for the panoramas
files declare, and `@duplicates` for items the collection holds more than once. `duplicates:` and a
folder's path lists, whole, the copy sets with an item in that folder or a folder within it, copies side
by side in one folder among them. An `@` word naming none of these is searched for as typed, so a
mistyped one never widens the search to everything, and a word typed alone is also offered as the `@`
words it begins that find something. A Commodore disk or tape is found by the name it gives itself and by
the names of the files it lists.

A year and a month find that month, the month named or, after a dash, numbered: `2022-may`, `2022-05` and
`2022-5` list the same items, while `2022-05-01` is a day and `2022-13`, which numbers no month, is looked for
as text.

A date scope - `original:`, `taken:`, `created:` or `modified:` - also takes an occasion, found on its days in every
year by the date the scope names: `original:christmas` finds the items taken 24 to 26 December,
`original:"christmas eve"` on 24 December, `original:"new year"` on 31 December and 1 January, and `original:easter`
from Good Friday to Easter Monday, worked out for each year - by the Orthodox date for `original:"orthodox easter"` and
for the Russian and Ukrainian names. An occasion also answers to its names in the other languages Diffractor is shown
in, where they name it - `original:vánoce`, `original:"štědrý den"` - whichever language is shown, and is written back
in the words typed. An occasion is left out and combined as any date term is - `-original:christmas`,
`original:christmas original:2019` - and has no order, so `<` or `>` before one finds none of its days. A plain word is
no occasion: `christmas` is searched for as any other word is. Typing the start of an occasion's name in English or the
language Diffractor is shown in, or after a date scope, offers the occasion unless it would find nothing, saying what it
covers and how many years and items it finds: "Christmas · taken 24-26 December · 23 years".

When a search answers a different question from the one asked, one line says so - above Items' results,
or in the empty listing when there are none - with the way out as a button, and nothing changes until the
button is pressed. Each count in it is what pressing lists, counted in the background, dropped when the
search changes, and left out where only walking folders could give it, as for a folder outside the
collection. In a search of the collection, two words that must both match, and that no item has both of,
say so with what each lists alone and offer either: "No item has both #ski (38) and #beach (89)", Show
either (127). A folder is read when a search names it, in the collection or not, but only its own items,
so one searched without its subfolders that lists nothing says it holds only folders, or that its
subfolders were not searched, and offers to include them. A word typed before a colon that names nothing
to search by is said not to be one, with the word searched for in its place, even when there are
results: "'abcdef:' isn't something Diffractor searches by, so it looked for 'beach'". A plain word that
names an occasion offers its items too, where they add any: Also show items taken at Christmas (2,277)
lists `christmas or original:christmas`.

An orange **Indexing** button heads the sidebar while the collection is indexed. It shows the percentage
once the total is known, explains indexing on hover and opens Options when pressed. It disappears when done.
An empty Items pane centres one message slightly above halfway, with a muted icon, heading, explanation
when needed and links below. **Searching...** waits 300 ms to avoid flashing during short searches.
An empty folder is distinct from a search with no matches. While the collection is being read, progress
appears in the centre of an empty collection search or on a lightly tinted line above visible results.
The first read counts items so far. Only a search of the
collection meets the collection's edge, so only its empty listing says that search covers the
collection's folders and offers to add more. A search for copies that lists nothing while the collection
is still being compared - its checksums and picture likenesses still being worked out - says copies are
still being looked for, and lists them as they are found; one of a folder the collection holds never
offers to add folders.

History entries keep query and selection. Back and Forward restore them, and move only once the target
navigation is accepted, so a refused or unavailable target leaves the history as it was; navigating
after Back drops the forward branch. Where the items selected have gone - deleted, or out of the results
once their copy went - Back selects the nearest that remains, the first after them or else the last
before them. Explore and Faces are steps too: opening one adds it after the listing beneath, Back from
what it opened returns to it as left, and Back from it returns to that listing. Their title bars offer
Close rather than separate history buttons; closing either leaves the history on the listing Items
shows. A task view is no step, so Back and Forward by key or mouse button do nothing there.
Parent broadens one narrowing at a time; the sibling folder commands stay at the same level and are
unavailable at either end of it.

Navigation from a map, chart, breakdown, summary, or group header changes the query only. Grouping,
sorting, and filters remain user-owned. Filtering removes hidden items from selection; removing the
filter does not reselect them.

Who, where and when are ways into the collection wherever they show: in an item's panel each person the
picture names, its place and its dates link to the items sharing them, and Explore shows the collection
by where and when, Faces by who. Show in Explore, on the item's menus and after its place in the panel,
opens Explore with its globe facing where the item was taken, close enough to see its neighbours, and its
timeline at the item's week, marked as the keyboard marks one. It unfolds older years when needed and
switches from Calendar to Places for an item with coordinates. Each is a step of the history, so Back
retraces the way taken.

Bubbles wait half a second for the pointer to rest on their target. In the sidebar, rows wait 150 ms, and the file-type
chart, map, calendar and face previews show theirs at once, but for the button on the map and the one after the faces. A
bubble that is up follows the pointer onto the next target at once, without waiting again, and refreshing a visible
bubble does not hide it.

**Refresh** (F5) reloads the current search without navigating away.

The sidebar lists the favorite searches first, as many as there are, in the order Options gives them. A heading starts a
group under a rule: it is not a search, so it has no total, opens nothing and the keyboard passes over it, and one with
no words is the rule alone. A favorite shows only with a title and a search. The star on the navigation bar adds the
search in view to the end of the list or takes every copy of it out. The sidebar updates immediately.
Leave the title blank to use the search itself as the title. Duplicates
follows the favorites, ruled off from them when they have headings. A new profile starts with Last 7 days; Christmas,
what was taken on 24, 25 or 26 December in any year; and the Desktop, Downloads, Pictures and Videos folders. A profile
holding its favorites in ten numbered places has them read in order, the unused places left out; one titled Christmas
whose search is exactly `created: dec.25`, the files created on Christmas Day, takes the Christmas search above, and one
the user changed is left as it is.

A sidebar search row fits on one compact line, with its icon and title on the left and its total on the right.
The total is the number of items clicking it lists. Its bubble breaks that total down by
media type, shows how many items from the current selection match, and can include a representative
picture. A star rating shows an example with that exact rating. The file-type chart shows an example
of the type under the pointer. Without a suitable picture the bubble still shows its counts.
Drive rows also show capacity and usage. **Show help tooltips** in Options also controls the
sidebar's hover bubbles. Right-clicking does not navigate: it offers actions
for the row, such as opening a folder or copying its path, followed by the sidebar commands. Away
from a row, only the sidebar commands appear. A tag or label row that would list nothing is not
shown; rating rows always are, being one scale. Predictions and sidebar rows navigate rather than
targeting an item.

The sidebar scrolls as one pane, from the charts through the search rows to the footer links. It uses the saved
width when present and otherwise sizes itself to the dialog font. Its file-type pie
shows the collection's item count and total size in its centre.

The sidebar's history calendar has narrow year columns, latest on the right, and month rows from
December at the back to January at the front, unlabelled but for five-year landmarks where the text
fits. Shaded blocks rise with the month's item count; the listed and hovered months lift in orange.
It is as wide as the sidebar, whose map and pie keep one size, so a wider sidebar shows more
years, not wider ones; earlier years fill any width left - ordinary years before a start worked out
from the collection, empty ones before a start year typed in Options. With no start year it works back
from this year by capture date, leaving out a thin or isolated tail of dates likely to be wrong, and
offers at least eight years; the start year brings in genuine older photos it leaves out. It opens at
the most recent years. A horizontal drag or the wheel pans it, a drag never selects a month, and Escape
restores where the drag began. A month's bubble, anchored beside that month, gives the date, counts and a
representative picture, and follows the pointer between months even with the sidebar scrolled.
Clicking a month searches its capture dates, or modified dates with Ctrl. Refreshes and relayout keep
the user's pan across sidebar widths and display scales, and navigating to an offscreen month brings it into view.

### Explore

Explore (F4), on the navigation toolbar, in the Navigate menu and behind the button in the corner of the
sidebar's map, which it expands, shows the whole collection at once: on the left where it was taken, on a
globe, or when, on a calendar of every year, and on the right when, on a timeline. Places and Calendar,
at the start of the status bar under the left half, choose its lens; Explore opens on Places until
Calendar is chosen, and then on the lens last chosen. Every part of either half is a search of the whole
collection, which a click opens in Items at once, changing the query only, as the sidebar does. Explore
acts on no selection; Close and Escape return to Items. Its
globe is [locations](locations.md#explores-globe)', as is what makes a
[trip](locations.md#trips-and-a-years-places). Explore stays as it was left while Diffractor runs - the
globe's facing and zoom, the day at the top of the timeline and the older years unfolded or not, even as
the collection changes - so Back from what it opened, or opening it again, finds it as it was.

The timeline reads from today back to the oldest dated item, under an introduction saying a date or trip
opens its items, which scrolls away with the dates and is omitted in a short window. Each year opens with
a header that stays at the top while the year scrolls under it: its number, its count, and chips naming
the places it was spent away from home. Each day is a bar growing with the items taken that day,
coloured by kind as the sidebar's pie is; alternate weeks are shaded, each with its count beside it;
each month is named beside its days, over the picture the sidebar calendar shows for it; and empty
months, and empty years, fold into one row saying so. The older years, before those the collection lives
in - the years the sidebar calendar offers, from the start year typed in Options or one worked out from
the collection - fold into one row at the foot naming them and how many items they hold. A chevron at
its start unfolds them into years like any other, on the timeline and the calendar alike, and folds them
again. A trip is a bracket beside its days, labelled with its place, dates and count, a label too long
for its room ending in an ellipsis. The scroll bar is a minimap of the timeline, as Items' is of its
list: the timeline drawn small at one scale - each month's picture a block, each day's bar as long as the
timeline draws it, each trip's pill beside them - with each year named where it starts, the names
standing still as the timeline scrolls, and a framed window over what the timeline shows.

The calendar has a row for each year the timeline shows, newest at the top, under the months' names, and
a column for each day of the year, 29 February among them. A day with items is shaded by how many, an
empty day plainly empty, and 29 February in a common year and days still to come are left as the ground.
A tick under the columns marks each date that comes back - in at least three quarters of the years shown
that could hold it, and in at least three - named where there is room with how often:
`26 Aug · 19 of 23 years`, a public occasion that keeps its date - Christmas Eve, Christmas, New Year - by
its name. While the older years are folded they are folded under the calendar too.

Clicking a week's days lists the week; dragging down the bars takes in a run of weeks, scrolling near
either end, and lists them on release. Escape or losing pointer capture cancels a drag without opening
a search. A month's name or picture lists the
month, a year's header the year, a chip that place in that year, a trip its place in its days, and the
older years' row every item taken in them. On the calendar a day lists that day, and a date's column,
pointed at over or under the days, lists that date in every year. Counts are by capture date as the
capture-date search reads it, so each is what clicking lists; a date's years are counted of those shown
that could hold it, and its preview's item count is what clicking it lists. Bubbles give a time's dates,
its photos, videos and other items, its trips and its picture - a day of the calendar's among them - a
place's name, dates and count, and a date's years and a picture taken on it.

Pointing at one half marks the other. A time lights the globe's clusters holding its items - only its place's, for a
trip or a chip - or its days on the calendar, and a globe showing none of them turns to them once the pointer has rested
on the time for 500 ms, unless the globe is zoomed in close, Explore shows a person's years, or Show help tooltips is
off. A cluster, a day or a date lights the days of its items on the timeline and marks the scroll bar where they lie,
however far off. The keyboard walks the weeks from the first in sight - Up and Down a week, Page Up and Page Down a
page, Home and End to either end, Enter or Space to list the week - and plus and minus zoom the globe. While the
calendar shows, Left takes the keyboard to it at the day the timeline stands at, as does Right before the keyboard is on
a week: there Left and Right step through a year's days, Up and Down go to the same date in the next year shown that has
it, Home and End to the year's ends, Enter or Space lists the day, and Right past the year's last day takes the keyboard
back to the timeline. Tab moves to the links: trips, the older years' row and its chevron, recurring
calendar dates or a person's faces, companions and review link. Arrows move between links, Home and End
go to the first and last, Enter or Space opens one, and Shift+Tab returns to the view.

A person's years are Explore scoped to someone named in Faces, opened by **Their years** at the end of
their page's header there or on their row's menu ([faces](faces.md#92-faces)); Back returns to Faces, and
Back and Forward come to Explore scoped as its entry in the history was. The left half then shows their
name, how many items are theirs, the years they span and the trips they were on; one face for each year
with their items, newest first - one face search found or a file's region places, or where there is none
the picture of the year - with the year under it; and the people most often with them, with how many
items they share. The timeline counts their items: those they are confirmed in, or that a file names them
in, solid, each once however many of its faces are theirs, and beyond them, faint, the items face search
only suggests them in, which bubbles count apart; a year or month only suggested is shown rather than
folded. Its trips are the collection's own that they were on, each counting their items. Every part
opens Items with its search narrowed to them: a year's face or header as `person:"Anna"! original:2019`,
someone most often with them as `person:"Anna"! person:"Jan"!`, and every other part as the whole
collection's search with their term first, so each count is still what clicking lists; **Review 2,279
suggested faces** opens their page in Faces, where the faces suggested as them are confirmed or ruled out.
Counts, companions and trips are of the items they are confirmed or named in alone. Where nothing names
them, Explore says that names come from the files or from face search, which stays off until it is
turned on - not while the collection is still being read, or face search is still finding faces. The
lenses and the globe's zoom are not offered; the review link, the faces and the people most often with
them lead the stop the timeline's links make, each named; and Explore opened any other way shows the whole
collection, where it was left.

### Faces

Faces (F8), on the navigation toolbar, in the Navigate menu and in the sidebar, shows the collection's people;
[Faces](faces.md#9-the-faces-view) owns the view.

## Selection And Viewing

Click the current star again to clear a rating. The number keys set ratings directly; 0 clears one.
For a RAW preview, **Show this RAW photo** renders just that photo without changing the preview preference.

A plain click selects just one item on release, even inside a larger selection. Ctrl-click (Cmd-click on macOS)
toggles the item on release. Checkboxes only appear when at least two items are selected. They toggle items on
press without starting a drag and disappear when the selection returns to one item. A plain click or toggle
sets the range anchor, even when toggling the item off. Shift replaces the selection with the inclusive range
from that anchor in display order; Ctrl/Cmd+Shift adds the range. Arrows, Home and End move focus and select one
item, Shift extends or shrinks the range one step at a time through the anchor, and Ctrl/Cmd moves only the focus
ring. Ctrl+Space toggles the focused item.
A click on empty space or a marquee that ends around no items preserves the selection, anchor and preview.

In Items a drag starts at five device-independent pixels of straight-line movement. An unmodified press on
an already selected item carries the whole selection. A drag from an unselected item, the background, or with
Shift or Ctrl/Cmd held draws a marquee instead. The modifiers at the press choose the mode: Shift adds to
the original selection, Ctrl/Cmd alone toggles against it, and neither replaces it. Tile highlights update
live, but the preview updates on release. The marquee stays anchored to the content as the gallery scrolls
near its top or bottom. If the marquee hits an item and leaves a selection, its last hit becomes the focus and
anchor. Escape restores the original selection during a marquee. At rest it backs out of the current mode
without deselecting the items.

On Windows the file drag shows the item's name or the selection count beside the pointer. Dropping on a folder tile in
the same window moves items there; hold Ctrl during the drag to copy. The result is reported after the background
transfer, which refuses existing destination names. These drops have no in-app Undo. Right-clicking an unselected item
selects it before opening a batch-oriented menu. The click that closes a menu is the menu's: its release selects
nothing. Select All targets visible items. While a text the panel shows - a description, a metadata row's prose - has
the keyboard, from a press on it until a press anywhere else, Ctrl+A selects its text instead and Ctrl+C copies the text
selected in it, or nothing when none is; the menus' Select All, Copy and Cut, and Ctrl+Insert, keep their item targets
([text to read](selection-controls.md#text-to-read)).

One selected media item previews, two compatible files compare, and other non-empty groups summarize; opening
media keeps the selection. The [selection panel](selection-controls.md#forms) defines the display for a single
file, a comparison, a summary or an empty selection. A comparison pin stays only while its item is selected.
Selection, focus, pin, hover and errors stay visually distinct, and every
list, grid and strip - Items' tiles and rows, a task's review, Faces' faces and groups, the selector
strip, Movie's timeline - draws them alike: the selection in the selection colour, muted while the
keyboard is in another pane, window or bar so it never reads as a hover; the item under the pointer
lighter, marked at once rather than faded in; the keyboard's place in a ring; a rubber band in one
translucent blue.

The arrows and the media keys step through the items, and Page Up and Page Down through Items' groups; a step on from
the last item starts again at the first, and back from the first at the last. With Stop at the first and last item, in
Options, a step from either end stays where it is, Page Up and Page Down stop at the first and last item, and Select
previous item and Select next item are unavailable at the end they cannot pass.

Beside a photo's or video's date, its panel - in Items and in Fullscreen - shows On this day with the number of years,
this one among them, that have items taken on its day and month, by the date an `original:` search reads: when taken,
else when the file was created. In Items it is a link to that day in every year, `original:dec-24`, which grouped by
date falls into years; 29 February finds only 29 February. It is there only once the years are counted and another year
has items. Related's On this day group is a sample of the same search. Options' Leave out of On this day names folders,
each with the folders in it, and people: its count, the link's search - as `-c:\folder\**` and `-person: "Name"` - and
the Related group leave them out, and a search typed never does.

Play controls the displayed audio or video and is remembered as Autoplay, the choice the Playback menu and Options show:
pausing turns it off, so the next file opens paused, and playing turns it on, so the next plays. Slideshow walks the
visible photos, videos and audio from the focused item, holding photos for the configured delay and playing timed media
to completion, and stops where no eligible item follows; continuing to the next item and Slideshow are separate choices,
and Repeat decides what happens at a sequence's end. Resume keeps the playback position in the rebuildable index, never
in the media. Seeking while paused updates the frame, progress bar and elapsed time without resuming playback. The wheel
turned over the scrubber jumps through what plays as , and . do - away from the user on, towards back - in Items and
over Fullscreen's panel while it shows; a scrubber that cannot seek does not take the wheel. Fullscreen cancels a
drag when its selection or playback target changes rather than seeking in the replacement. Resting on the scrubber
shows the time under the pointer and a preview frame for video. When two videos are selected, the paired tracks seek
both clips to the same elapsed time, holding the shorter clip on its last frame. Audio comparison shows duration, codec,
sample rate, sample type and channels, rather than playing both files at once.

In Items, the audio, SID and tracker monitors use the fitted preview space above the selection panel. Elapsed and
total time flank the scrubber on the same line as Play and the Playback options icon, which opens the playback menu.

In Fullscreen, audio, SID and tracker monitors use the same overlay as video. Details switches between the monitor and
the selection information. Below 720 DIP the playback row moves to a separate strip to leave room for seeking.
Short previews keep whole tracker rows or compact SID
voices; when those cannot fit, click the Fullscreen prompt to expand the preview.

In Fullscreen, a single photo, video or audio monitor fits the client area. The description, when present, sits in a padded
panel on the left in normal body text.
The [selection heading and viewing controls](selection-controls.md#singular-media) sit in the center, with playback
controls for video and audio. A single row of thumbnails in the bottom-right 30% keeps the current item centered.
Drag the top rail upward for fewer, larger thumbnails, or click a thumbnail to select that item.
Audio controls stay visible, and the SID and tracker monitors are centered above the panels. Photo and video controls fade out
after five seconds without pointer motion and fade back in on movement without resizing the media.
Zoom, comparisons, and the separate Presentation window keep their own layouts.

Only Items and Fullscreen show what plays, so opening any other view - Explore, which Back can return
to, Faces, Options or a task - stops a Slideshow and pauses a video or a sound, rather than leaving them
going on behind it; Autoplay stays as it was. Options plays on again as it closes.

Playback and a Slideshow go on while a menu is open or a command runs, but the sequence waits - an item
ending meanwhile holds at its end until the menu or command has gone - since both act on the selection.
A command that changes or removes the playing file - Delete, Rename, Move, a metadata write - stops it
and lets go of the file first.

A Commodore 64 SID tune plays as audio, emulated rather than decoded, always from its start. Its file does not say how
long it lasts, so a silent copy is run far faster than it plays: a tune that falls silent ends as its last note dies
away, and one that starts again from where it first repeated plays through once and fades out over three seconds as it
starts again; a pause, or a phrase played over and over before the tune moves on, is not its end. Until that run has
answered, and for a tune it cannot place within thirty minutes of play, a tune plays for three minutes, fading out over
the last three seconds. A file's duration is that of the tune it starts on: three minutes until that tune is displayed
and the run has found its length, which the index then keeps in its place - for `duration:` and a comparison - until the
file's bytes change. In place of the visualizer, the media view and the selection panel show the SID monitor - each
voice's waveform, note, envelope and ADSR, the chip's output, filter and volume, and the registers the tune writes - as
panels of the media stack (voices, output, filter, register grid), with the selection panel under them naming the tune.
Voice panels wrap with the width; where two parts fit side by side at full size, the output stands over the filter
beside the register grid, and where the grid has given way the output and filter share a row. Short of room, the monitor
is drawn smaller, down to three quarters of its size, before it gives up parts
([selection controls](selection-controls.md#presentation)). Play and seeking are the ordinary media controls, whose time
labels move below the track in a narrow transport rather than seeking being hidden. In Items and Fullscreen, the
monitor's voice controls mute or solo a voice. For multiple tunes, numbered buttons select a tune directly.
Use the wheel or the horizontal scroll bar to reach more buttons. The selected tune comes into view when it changes.
The monitor stays within 896 DIP at native scale.

Tracker modules play through libopenmpt with their own duration, seeking, pause and sequence end, on the same transport
and stack. The centered monitor shows up to 33 rows at native scale, with 640 DIP for four channels and more
width for extra channels. Its panel shows where the module is - order, pattern, row, tempo and speed, as much as fits -
over the pattern under the playhead, coloured as a tracker colours it and centred when narrower than the panel. Channel
headers - number and level - and row numbers stay in view as the rows scroll. The channels a played pattern uses are
shown, from the first; as the panel narrows each cell gives up its volume, then its effect, then its instrument, and the
channels too many for their notes alone are left out. Following playback, the pattern scrolls smoothly through a bar
across its middle, the patterns before and after fainter above and below; paused, the playing row rests on the bar.
Follow toggles that tracking; the wheel over the pattern browses its rows instead. Its song message shows as the
module's comment, in its description. In Items, sortable Samples and Instruments tables follow the selection
panel when the module provides them. Fullscreen keeps the monitor without the tables.

Other audio shows the visualizer as a panel of the stack: its bars ([rendering](rendering.md#backends) says how each
renderer draws them).

A Commodore 64 disk (D64, D71, D81, G64), tape (T64, TAP), Lynx archive (LNX) or program file (PRG, P00) shows its listing in the C64's blue and its
own characters, a directory's graphics among them, where media shows, above the item's panel, and a program file's
listing, or a tape's that holds one program, has Start under it. A cartridge (CRT) is drawn as Commodore's own: a black
shell in the original's proportions, standing as it goes in, with its grip ridges, its title on a silver label and the
board's gold contacts, and Start under it. The shell scales down if it needs to leave room for Start. Click Start,
the cartridge, or a runnable directory row to launch it. Items and Fullscreen show the running C64's screen without
stretching it. Back stops the program and returns to its media panel; Back remains available if the program fails to
start. Before launch, Fullscreen shows a cartridge above the item's panel, but not a listing: Diffractor's mark stands
in its place. In the item list a disk is drawn as a floppy and a cartridge as one.

An archive that holds one C64 file, or the four parts of one Zipcode disk (`1!NAME` to `4!NAME`), beside nothing but
notes and pictures is shown and started as that file. Any other archive keeps its table; double-click a C64 file in it,
or select it and press Enter, to show that file, and Back beside Start, or Escape, returns to the table. Every part of a
Zipcode disk opens the whole disk. Nothing is unpacked beside the archive, and a file of 8 MiB or more is not opened. A
TAP loads as its own tape does, the emulator running as fast as it can and silent until it has. A `.tap`, `.lnx` or
`.g64` that is not the C64's, such as a ZX Spectrum tape, is shown as any other file. Search finds a C64 file inside an
archive by the archive's name only.

Video thumbnail preview follows the pointer. While a frame decodes, only the newest waiting position is
kept. A completed frame can show while the pointer is still over the same video, but only the result
for the latest position replaces the thumbnail and is saved in SQLite. Leaving a tile or changing the
file discards its in-flight preview. Preview does not hydrate offline files.

### Another screen

Where the computer has more than one monitor, Show on another screen - at the start of Items' status bar, its arrow
pointing to the side that screen is on, after Fullscreen in the main menu and a picture's menu, in the Playback menu,
and Shift+F11 - shows the selection full screen on a monitor the window is not on, while the window goes on showing the
list and the selection panel beside it, so the details can be read while the picture is seen at its full size. Options
names that monitor: Automatic, the default, is the first one the window is not on; a monitor chosen there - listed by
the name it gives itself, numbered from the left where two share one, or by its size where it gives none - is used
wherever it is not the window's own, and Automatic stands in while it is unplugged or holds the window, the arrow
pointing whichever way the screen used is. It shows what Fullscreen shows without the panel: a photo, a video or a
comparison filling the screen on black, and anything else as Fullscreen's stack of panels. It shows the same display -
its playback and subtitles are the window's - laid out at the screen's own size with the picture decoded for the larger
of the two, and follows the selection as it changes, fitting each new presentation to that screen without requiring a
window resize. With nothing to present it shows only Diffractor's mark, centred on black, without the application name.
A photo zooms there apart from the window ([zoom](zoom.md#another-screen)). It takes no keyboard. Close fades in over
its top right corner, moving nothing, while the pointer moves over it, and turns it off. The choice is remembered; the
screen goes while the window
is full screen or minimized, or when there is no other monitor, and comes back when the window is neither and there is
one. It moves when the window moves onto the screen it was on.

Captions on the other screen, off until chosen in Options or the Playback menu - which offers it where there is another
monitor - adds one quiet line across the foot of the screen under a photo or a video shown alone: when it was taken,
where and who is in it, as `24 December 2019 · Prague · Anna, Jan`. The date is the Original date; the place the most
particular one the file names, else the one its location is known by; the people those the file names that the face book
does not say are someone else, then those confirmed, six at most and a count of the rest. A field that is not known is
left out. The line shows while what plays is paused, and otherwise for five seconds after the last key, press, wheel
or pointer move in Diffractor's windows - fading in and out; subtitles rise clear of it. Anything else shown there has
none.

## Films, Series, And Music

A film is named by its title and year, and an episode by its number and title (`S01E02 · Title`), in a tile's bubble.
Grouping by album or show orders a show by season and episode and an album by disc and track. What makes a video a film
or an episode, and what each collection folder holds, belong to [metadata.md](metadata.md#films-episodes-and-music).

`@movie` (or `@film`) and `@episode` (or `@tv`) find films and episodes, and `@inprogress` (or
`@watching`) media started and not finished. When an episode ends with Continue with the next item on,
or in a Slideshow, play goes on to the next episode of its show among the visible items - by season,
number and air date - before the next visible item.

Subtitles show over a playing video from its own text and picture tracks and from subtitle files beside
it (`Movie.srt`, `Movie.en.srt`, `Movie.en.forced.srt`). Only a language, or a flag - forced, SDH, CC -
after the video's name pairs a file with it, so another film's `Alien.Resurrection.srt` is never
`Alien.mkv`'s, and a subtitle renamed, moved or imported with its video keeps what it adds
(`New.en.forced.srt`). Options say when subtitles show by themselves - for speech in another language
(the default), always, or never - and in which language, by default Diffractor's own. A forced track,
translating only foreign speech, shows even with subtitles off. The playback menu's Subtitles section
offers Off and every track and file, and a choice there holds for the item until another is shown. Text
keeps its track's bold, italic, colour, alignment and position, and lines rise clear of the media
controls ([rendering](rendering.md#subtitles)).

## Collection Presence

Presence distinguishes direct membership from possible-copy evidence:

- **In collection** means this file path belongs to a collection folder.
- **Possible copy**, **Possible newer copy**, and **Possible older copy** compare an outside file with
  likely collection copies and state uncertainty explicitly.
- **Outside collection; no possible copy identified** is a completed absence of current evidence,
  not proof that no copy exists.
- **Checking presence** is incomplete work and cannot publish an absence result.

Presence supports browsing and import decisions. It never chooses a keeper, recommends deletion, or
adds a candidate to the command target. [Collections](collections.md) owns duplicate evidence parity.

## Related Items

Related items searches the indexed collection from one focused anchor and changes no files. Each
result appears under its strongest relation only, in this order: possible copy, same film, same album,
same series, nearby capture time, the same capture day and month in another year - On this day, less what
Options leaves out of it - and nearby capture place. Each group is bounded and ordered by closeness: On
this day's by the years between, then the time of day.

Same film gathers other files of the anchor's title and year: another release, or one file kept in two
folders. It is evidence to compare by size and resolution beside the anchor, not a copy claim, and like
every relation it never chooses which file to keep.

Copy identity is [collections](collections.md#7-redundancy-one-relation-three-questions)' relation, shared with
duplicate search and Presence. Related results never become targets automatically.

## Metadata, Editing, And Files

Metadata persists in media or sidecars; the index is a cache. [Metadata](metadata.md) owns format and
tag support, and [File I/O](file-io.md) owns write safety and read-back.

Outside Edit, rotating several items always asks before overwriting originals. For one item the confirmation
can be turned off in the dialog or in Options. Cancel leaves both the files and the preference alone.
In a folder, Paste saves a clipboard picture as a new PNG when there are no clipboard files. It keeps existing
files and uses a numbered name if needed. On Windows, dropping a bitmap from another application into the
Items grid also saves a new PNG in the current folder. The source is always copied, never moved.
Before staging files for Windows Disc Burning, the confirmation names the item or shows the selection count and size.

Edit holds photo adjustments as a draft: Save updates the file, Save As requires an unused name and opens the new file,
Reset changes only the draft, and leaving a changed draft offers Save, Don’t Save, and Cancel.
For photos and recordings, a change to the source's contents, size or timestamps stops the save. Reopen the file to
review it. A save never clears a newer draft or takes it to another item.
Diffractor writes JPEG, PNG, WebP, JPEG XL and AVIF, so a photo in one of those saves over itself,
keeping its bits and its HDR. Any other - a RAW, a HEIC - saves beside it under a name of its own:
`<name>-edit.jpg`, numbered past names already taken and never the same name with `.jpg`, which beside a
RAW is the camera's own JPEG; or `<name>-edit.avif` for a HEIC holding more than a JPEG keeps - more than
eight bits, HDR, or a gain map. A HEIC's turn alone saves over it, as Rotate turns one. An HDR photo too
large to edit in HDR is never replaced by the standard-range picture its edit was made on: the save is a
copy beside it. A copy in a format that cannot hold a photo's HDR or its gain map says so before it is
written, and a save with pixel changes backs up the file it replaces when that option is on
([File I/O](file-io.md#writing) says how precision, HDR and gain maps are kept). While source pixels are
loading, unreadable, or refused as too large, Edit shows that state and withholds pixel operations
rather than editing a placeholder.

Adjustment rows put their labels above their controls when a narrow pane would otherwise leave no usable
slider and numeric field; resizing never changes a value. Above the colour sliders a histogram shows the
photo's red, green and blue as the edit leaves them, counted from a sample of the preview as it is
graded, each byte read as somewhere within its step so tones an edit stretches count as smoothly as they
shade; each level stands by the square root of its share of the fullest, so a spike of shadow or white
leaves the rest of the tones plain to see. Under it a handle each for the darks, midtones and lights
stands where its slider has moved that point of the tone curve - a fifth, a half and four fifths along,
a tenth either way at most; dragging one, or the histogram above it, moves the slider, Escape takes a
drag back, and a double click returns the handle to 0. A round handle beside the photo's left edge,
clear of the photo where there is room, compares the edit with the original: held, its line follows the
pointer, with the original left of it as the file shows it - whole, upright and in its own colour - and
the photo right of it as the edit will save it - cropped, turned, straightened and coloured - each fitted
to the view, so the two sides are a true before and after. The crop's frame and handles wait meanwhile;
let go, the handle slides back and they return. Dragging inside the crop moves it at its own
size, stopping at the photo's edges, and Escape takes a crop or compare drag back. Turn on **Preview**
in the status bar to fit the original
and the edited crop side by side, without the slider or crop handles. The checked button shows when
Preview is on. The filmstrip sits below the pictures, leaving the controls the full height beside them.
**Save & close** takes the same save and format decisions as **Save**, then returns to Items only after
the current edits have been written successfully. If it saves a copy, Items opens that copy.

Edit also opens a video or a sound file and edits it losslessly: a save re-muxes the file, copying its
packets into a new one with nothing re-encoded, as re-encoding is the [Movie mixer](movie.md)'s work.
A file in a format Edit writes back - MP4, QuickTime, M4V, 3GP and M4A, Matroska and WebM, MPEG-TS, AVI,
WMV and WMA, FLV, MP3, AAC, FLAC, Ogg and Opus, WAV and AIFF - is copied in its own format; one in any
other format FFmpeg reads, such as an MPEG program stream, is saved as an MP4 beside it (`<name>-edit.mp4`,
chosen in the dialog Save As shows). A SID tune or a tracker module has no packets to copy, so Edit does
not open one. The draft is a trim - the handle at each end of the scrubber, or I and O at the frame shown -
the sound taken out of a video, and, in the MP4 and QuickTime family, a quarter turn players take from the
track. The preview shows the current frame. Click or drag the playhead to seek without changing the trim.
The upper line spans the original recording and marks the previous range while you drag a handle.
The lower bar highlights the part to keep. A handle previews its frame until you let go; Escape cancels
the drag. Playback pauses where the trim ends, and a video plays silent or
turned as it will be; the status bar lists the trim's start, end and length, the sound removed and the
turn. Each end keeps the frame shown, every picture stream copied from a key frame of its own: an
MP4-family copy starts on the chosen frame, hiding with its edit list what it keeps from the key frame
before, while any other starts at that key frame, as the panel says.

Save As offers the file's own format, under each of its extensions, and MP4 wherever an MP4 holds the
file, the panel naming what an MP4 would leave out. A save rebuilds the file's index, sizes and
timestamps, so Save As with no changes repairs a file other players will not play; a file FFmpeg cannot
read is said to be so, and is neither edited nor repaired. A stream the format cannot hold - an Apple
metadata track, a GoPro data track, a QuickTime file's cover - is left out, as the panel says before
anything is saved. The copy keeps the file's tags, the chapters inside the trim, its timecode, its cover
art where the format holds one, its XMP packet, rating and tags, and a backup of the original when that
option is on; a subtitle file beside it is left as it is. Two save options shape the copy: an MP4-family
file can have its index written before its media, to play while it downloads - one that had it there
keeps it there - and a damaged file can be repaired, the copy reading on past what cannot be read,
leaving out packets whose timing cannot be mended, and saying what it left out and where it ends. A save
can be cancelled until its file is replaced, and fails, leaving the file as it was, on a source that
cannot be read to its end unless repairing, or whose timing starts again part way - a recording, or clips
joined end to end - saying where. A repaired copy that left part of the file out replaces it only behind
a fresh backup. If the backup name is taken, use Save As ([File I/O](file-io.md#writing)).

Metadata and Tags operate on the complete visibly selected set. Edit metadata stacks General and
Copyright in a wider column beside Media and Dates. The columns stack vertically when the editor
pane narrows. The editor starts at 60% of the available width unless the batch divider has a saved
position. Description has the most writing space. Edit metadata shows every field holding
what the selected items hold - a single item's own, or the value every item selected agrees on - and
follows the selection as it changes, keeping whatever was typed into a field. A field is written only
while it holds something other than what it opened with, which ticks its box, so the editor opens with
nothing ticked and a field typed back unticks; clearing a field removes its value, and a box ticked by
hand writes the field as it stands. A field the items disagree on opens empty and says they differ, and
is left alone unless it is changed. Comment, Synopsis, Description and Copyright notice are wrapping
text fields with separate apply checkboxes. Edit description opens the same editor with the keyboard
in Description. A photo's title, description and comment go to Windows' own tags as well as the packet, so
Explorer shows what Diffractor does, and where Windows' own tags hold other text the item's description
lists it beside the item's own ([Metadata](metadata.md#windows-own-tags)). Date adjustment applies one shift
while preserving relative offsets; items without a known date receive the chosen start. Rotation changes
selected originals. Single-photo confirmation shows the thumbnail before and after the turn. Multiple
items always get a summary for review. Convert/Resize creates output and retains
sources. Even Replace gives a copy a numbered name rather than writing over a selected original.
Run refuses a source whose size or modification time changed after review. The size limit
reduces what is larger than the limit and never enlarges what is not, as its
review shows. The size limit and conflict policy precede the save options, which show only the selected
format's settings, and switching formats keeps each one's settings. Every encoder-quality row fills the
available view width and puts the label, slider and editable value from 1 to 100 on one line, like the
colour controls. WebP, JPEG XL and
AVIF place **Lossless compression** beneath that row and preserve the last quality value while lossless is
on. Share hands the complete visibly
selected set to an app chosen in the system share sheet, or to an email draft where the system has none.
Files its options leave unchanged go as themselves; converted, resized or zipped copies are staged in a
temporary folder and kept until the next share, since the receiving app may read them later, and a photo
resized in a format Diffractor does not write goes as a JPEG. Sources are never changed.

**Favorite Tags** offers selectable workflow tags alongside free text. Both edit the same draft until OK.
Paired episode, track and disc numbers read as number **of** total. When numbers or dates differ,
the hint is beside the checkbox rather than inside the value.

The editor beneath **Tags to add or remove** completes the tag being typed at the end of the field -
one being taken off, after its `-`, too. It offers matches from the collection's tags, the most used
first, then the favourite and recent ones, quoting a tag that holds a space as the field needs.
**Configure favourite tags** opens with the cursor in the wrapping editor. Enter starts a new line;
OK saves the list and Cancel leaves it unchanged.

Copy to, Move to and Open with show the selection and up to three thumbnails under the title. Search
has focus immediately. Up and Down highlight a result, Enter confirms, and Escape or Close cancels.
The action and Cancel sit at bottom right. Copy and Move put a folder icon beside search to browse
and an option to open the destination afterwards at bottom left. The folder list starts on the
destination last used and shows the recent destinations while nothing is typed; otherwise it finds the
folder typed among those the collection holds or was shown, the recent destinations, and the user's own
whether or not the collection holds them - home, Desktop, Documents, Downloads, the media folders and the
sync clients', with the folders in each; a path typed part way is finished from the folder it is in. A
folder whose own name answers what was typed comes first - all of the name, then its start, then the start
of a word in it - before one found by the folders above it, how often a folder was a destination ordering
those that answer alike. Up and Down in the edit step the list and put the folder in the edit; a path typed
there is the destination whether or not it is listed, and accepting while the search is still running waits
for its answer. When files are already at the destination the user is asked whether to keep both, the default,
replace them or cancel; the copy or move runs in the background, and the destination becomes the newest
recent folder.

Open with shows the same design: an edit that filters the list by every word typed, and the applications
that open the selection's kind under it, with the tools that take it. Those used last come first, then the
most used, then by name, so Enter takes the usual choice. The application starts once the dialog has gone;
one that fails to start is said so and is not remembered among the recent applications.

Collisions use Replace, Skip, Auto-rename, or Block Run; two plan rows claiming one destination are a
collision, and a file Import leaves as previously imported is none, whatever its destination holds.
Delete distinguishes recoverable Recycle - to the Recycle Bin on Windows, the desktop's Trash on
Linux - from confirmed permanent delete, and asks first only when its confirmation option is on - except where
an item cannot be recycled: a network share, or a drive mapped to one, has no Recycle Bin, and on Linux a
network mount, a Windows drive under WSL or a memory file system has no Trash. There Delete always asks, once,
saying the items will be permanently deleted, and the system, recycling what it can, does not ask again. When
a requested Recycle would destroy an item, Windows asks before removing it, and Windows' own Recycle Bin
confirmation, if on, may confirm ordinary recycles too; Linux has no one to ask, so an item the Trash cannot
take stays where it is and its delete fails, as an error says.

What Delete or Move takes away leaves the listing at once, the rest keeping its place; when the
selection went, the cursor lands on the item that followed it, or the one before at the listing's end.
In a listing of copies the cursor passes over a copy whose others all went, which leaves the listing as
the index finds it has no copy left. The search is not run again for it, so a search the index answers
never lists a deleted file while the index catches up; the index learns of the change, and a moved file
the search still matches is listed again where it went.

### Recent changes

The session's changes stay in sight, so the items being worked on are never lost among the rest. Each change made to
files - a rating, label or tags, a location, a person renamed in the files naming them, a turn, a saved edit, a batch of
metadata or dates, a rename, a copy, move or paste, a conversion, an import, a movie - is kept, newest first, under what
it did: `Rating: 4`, `Tag: +beach`, `Rename`. The same change to the same items again is one change, and the latest
dozen are kept. Recent changes, in Items' status bar and the Navigate menu, lists them with how many items each changed,
a sidecar counted with its item; picking one opens their folders as one search with those items selected, wherever they
are, since a renamed or moved item - or folder - takes its changes along. The list lasts the session, as zoom and scroll
do; the files hold what was done.

### A tag everywhere

A tag's row in the sidebar offers **Rename...** and **Remove from N items...**, N being the row's own
count. Either opens Tags on the items in the collection holding that tag, whatever case or Unicode form
they spell it in, fixed as it opens - not on the selection, so the selector strip goes - and lists each
with its tags after the change before anything is written. An item Diffractor cannot write - read-only,
or in a format it keeps no tags in - is listed saying so, and left out. Remove takes the tag off; Rename
puts the name typed in its place, offering the collection's tags with a word starting with what is typed,
the most used first. A name another tag already has joins the two: an item holding both keeps the one it
had, spelled as it was, once. Other tags stay, and saved searches and favourites are not rewritten. Each
item is read again just before it is written, and one changed since the review is skipped and listed.
The result offers Undo.

### Undoing a bulk change

A bulk change - a tag renamed or removed everywhere - keeps exactly the items it wrote and, for each, the edit that puts
it back: a removed tag returns as the item spelled it, and a rename is reversed without touching tags added since. Undo
is offered in its result, in the status bar, until a later bulk change that writes something replaces it or Diffractor
closes; meanwhile Recent changes ends, under a rule, with an entry bearing Undo's icon, which opens Tags on what Undo
would put back on each item, with Undo to press. Undo reads each item again first: one that no longer holds what the
change wrote - the new name taken off, the old tag back - has been changed since, and is skipped and listed rather than
written over. What a failure or a cancel kept Undo from reaching stays to be undone; what it put back or skipped does
not. The undo is itself a change Recent changes lists.

Places written by Locate's [Places from nearby photos](locations.md#places-from-nearby-photos) are a bulk change too:
Undo takes out each coordinate the change wrote, skipping an item whose place has changed since, and that entry opens
their review in Locate rather than Tags.

## Guided Operations

Import, Sync, Convert, Metadata, Date, and batch Rename follow one state grammar:

1. Scope and destination.
2. Complete visible target and count. Metadata, Tags, Date and Convert name a single target instead of counting it.
3. Options, collision policy, and recovery.
4. Analyze a snapshot. Import and Sync prompt for Analyze on the status line before a review,
   never in place of a completed empty review, progress or an error.
5. Review actions, overwrites, skips, and permanent effects.
6. Revalidate and Run the approved snapshot.
7. Retain per-item Succeeded, Failed, Skipped, and Canceled results.

A finished run keeps every row and column of its review and adds a Status column - Success, Failed,
Skipped or Not run - dimming the rows that did nothing. Its status line says what it did, then why any
rows did nothing, and keeps the review's status when it reports neither.

The review's Action column in Import and Sync shows each action's icon before its word.

Review rows are picked out as listing items are selected, by click and by the [keys every list
shares](#keyboard), Ctrl+A picking out every row. Copy copies the rows picked out as text, a line a row
with tabs between columns, and Escape lets them go before it closes the task. Picking out rows changes
nothing the task acts on.

The review's columns start at a fixed width, and the table scrolls sideways when they are wider than the view. Dragging
the divider after a column resizes it, down to a column's least width, and a double-click on the divider fits the column
to its heading and the rows in view. A column's size lasts while Diffractor runs, and Rename's until it is opened again;
the sort lasts until the task is opened again, and a fresh analysis arrives in the user's sort order. The comparison's
table uses the same divider gestures.

Clicking a heading sorts by its column, from the start or the least - a second click reverses it, and a third restores
the review's own order; rows with nothing in the column come last. Every table draws its headings alike, the sorted
column marked with a chevron, and cuts a value too wide for its column off at the column's edge.

Changing scope, target, options, destination, or relevant files invalidates the analysis. Cancellation
stops future work and reports partial completion without claiming rollback. Import history is not
duplicate proof; Sync names both endpoints and direction, and applies full-path collection exclusions to
the corresponding folders of both trees. Convert carries the reviewed collision decision through final
publication: a destination that appears or changes after review is refused rather than overwritten.

Sync disables deletion on a side while it is a copy source for files missing on the other side. Files of
different sizes with modification times within two seconds are conflicts: both versions stay in place.
An incomplete directory listing blocks the run. Before a permanent deletion, Sync checks the reviewed file's
contents and verifies that the other roots are accessible and the counterpart is still absent. Replacements
and deletions require confirmation, with Cancel selected by default.

Import stops before copying or moving if it cannot list a source folder. Replace never overwrites an earlier
row's import. A complete run opens the destination; failures, skipped collisions and warnings keep the
results visible. Selecting review rows in either view does not limit the run.

Import skips files that are not photos, videos or audio unless its check box is cleared; a photo's sidecars still go with
it. The review's status names the destination first, and says when it is outside the collection. A file to import whose
size and checksum match a file the collection index knows, under any name, is marked as already in the collection. The
mark is a warning: the file is still imported, or moved where Move is on. Marking reads a file only where the sizes
match and the index holds no checksum, and does not fetch an online-only collection file to compare it, so an unmarked
file is not proven new. The windowless import does not mark such files.

Import's sources are radio buttons, one chosen at a time: the selection, the OneDrive camera roll, each removable drive holding media, each phone or camera a
cable connects as a device rather than a drive, and another folder. A device has no path to read, so Analyze first
copies what its `DCIM`, `Pictures` and `Videos` folders hold into a staging folder of Diffractor's own, keeping the
device's folders, names and times and showing how far it has got: what an import already took stays on the device, what
an earlier Analyze staged is not copied again, and what the device no longer holds goes. What is still to copy must fit,
with room to spare, on the drive staging is on, or Analyze copies none of it and says how much more room it needs. The
staged files are then analyzed and reviewed as a card's are. A file the device will not give up - kept only in the
cloud, or still being written - is named on the status line and the rest staged regardless; a cancelled Analyze stages
nothing. Import disables Move for devices, and removes the staged copies once a run, leaving Import or
choosing another source is done with them. Each running Diffractor stages in a folder of its own, and opening Import
clears what instances since ended left there. A device offering nothing - locked, or asking whether to allow the
computer in - is said to be so, with a request to unlock it. A device that will not open at all - on Linux, most often a
phone the file manager has mounted - carries the platform's sentence for why under its button, and Analyze shows it
rather than finding nothing. Windows reaches such devices through Windows Portable Devices, Linux through libmtp.

Import also runs without the window, as the `import_files` tool ([MCP](mcp.md)) a schedule
can run: it reads a folder, and plans and copies it as Analyze and Run would, with Import's settings
where the call gives none. It takes only what no import has taken before, by the history it keeps with
the window's Import, whatever Ignore previously imported items says, and where the window would ask - a
file Replace would write over, or a name Block run finds taken - it copies nothing and says why. A
folder whose files cannot be listed - a card that stopped reading, access refused - fails the import
rather than passing for empty, and when that is the folder it was given, it copies nothing.

### Name templates

Rename's template and Import's folder structure name what they make from text, `#` for Rename's
numbering, and tokens in braces, read from each file; a file without a token's value gets `Unknown`
in its place. A token is a property's name, in any case:

- The file and when it was taken: `{name}` (also `{file}` and `{filename}`), `{created}` as `yyyy-mm-dd`,
  `{year}`, `{month}`, `{month.text}`, `{month.short}` and `{day}`.
- What it is given in Diffractor: `{title}`, `{rating}`, `{tags}`, `{label}`, `{description}` and
  `{comment}`.
- Where it was taken: `{place}`, `{state}` and `{country}`.
- What took it: `{camera}`, `{camera.manufacturer}` and `{lens}`.
- Music, films and series: `{artist}` (the album's artist where there is one), `{album}`, `{genre}`,
  `{composer}`, `{performer}`, `{publisher}`, `{show}`, and `{season}` and `{episode}` in two digits.
- The rest a file can hold: `{album.artist}`, `{synopsis}`, `{encoder}`, `{bitrate}`, `{audio.codec}`, `{video.codec}`,
  `{pixel.format}`, `{color.profile}`, `{raw.file}` and the `{copyright.creator}`, `.credit`, `.notice`, `.source` and
  `.url` tokens.

## System States And Consistency

Surfaces distinguish loading, searching, empty folder, no results, filtered results, unavailable
scope, indexing, offline, download required, unsupported, and decode failed. Each state names its
scope and next action; blank content is not an error message. A review, a timeline or a pane with
nothing to show says so in faint text centred in its space, and a group's header in Items and a year's
in Explore's timeline are shaded alike. After bounded image-load retries fail, Items and Fullscreen show
the decode failure in a drawable media area, even when the image's dimensions are unknown, rather than a
blank area or a thumbnail presented as the loaded image. A changed source can be loaded again.

Long work shows operation, current item, completed/total counts, and Cancel. The taskbar button shows the same progress,
and flashes when work ends while another application is in front. Results and actionable errors remain afterward.
Progressive results apply only to the requesting scope and generation. Visible state converges after source changes
without unrelated input; [design](design.md#view-invalidation) owns the invalidation ordering.

Animation carries no meaning and completes immediately in software rendering or when the system
disables client-area animation. Durable preferences persist; transient focus, selection, pin, zoom,
and operation progress do not.

After a crash, unattended indexing skips the media blamed for it, though the user can still open them, and repeated
unsettled launches start safely, keeping the collection and user data ([design](design.md#crash-loop-protection)).

Network capabilities independently disclose trigger, transmitted data, recipient, purpose, and
disable control. Aggregate feature-use diagnostics contain no stable user ID or file information.

## Where this lives

- [model.c](../src/model.c), [model.h](../src/model.h), [model_display.c](../src/model_display.c) and
  [model_display.h](../src/model_display.h): scope, navigation, selection, display, and view transitions; stepping
  through the items and groups, and stopping at the ends, is `df_view_state_next_item` and
  `df_view_state_next_group_item` in [model_selection.c](../src/model_selection.c).
- On this day: the panel's link and count in [model_selection.c](../src/model_selection.c), counted by
  `df_index_state_years_of_matches` in [model_index.c](../src/model_index.c); its search and Related's group in
  [model_search.c](../src/model_search.c); what Options leaves out of it in [model_related.h](../src/model_related.h).
- [app_toolbar.c](../src/app_toolbar.c) and [app_commands.c](../src/app_commands.c): each command's availability,
  disabled reason and keys; [app_commands.h](../src/app_commands.h): the commands, their targets, handlers and menus;
  how long bubbles wait: libdesktop's theme, the sidebar's `tooltip_delay`s in [app_sidebar.c](../src/app_sidebar.c),
  and `DF_BUBBLE_DELAY_HELP_MS` in [ui_view.h](../src/ui_view.h), which Explore's globe waits before it turns.
- [app_search.c](../src/app_search.c), answering libdesktop's `UI_Q_COMPLETIONS` through
  `df_address_box_fill_completions` in [ui_controls.c](../src/ui_controls.c), [model_search.c](../src/model_search.c),
  and [model_tokenizer.h](../src/model_tokenizer.h): address editing, parsing, and matching; the occasions' names and
  days in [model_search.c](../src/model_search.c), and a folder left out in
  [model_search_index.c](../src/model_search_index.c).
- [view_items.c](../src/view_items.c), [view_items.h](../src/view_items.h), and [view_media.h](../src/view_media.h):
  Items, selection presentation, and Fullscreen. Items' minimap is in [view_items.c](../src/view_items.c); another
  screen is in [view_media.c](../src/view_media.c) and [view_media.h](../src/view_media.h), shown by
  [app.c](../src/app.c) on a monitor of libdesktop's `pf_monitors`, chosen by `update_other_screen_with_monitors`;
  Options lists the monitors in [view_options.c](../src/view_options.c), and the caption is
  `df_view_state_other_screen_caption` in [model.c](../src/model.c).
- Jumping through what plays: `df_view_state_seek_steps` in [model.c](../src/model.c) and
  `df_display_state_seek_steps_target` in [model_display.c](../src/model_display.c); the wheel over a scrubber steps
  libdesktop's timeline slider by the `wheel_step` [view_items.c](../src/view_items.c) and
  [view_media.c](../src/view_media.c) give it.
- The line that says how a search was answered: `df_make_search_notice` in [view_items.c](../src/view_items.c),
  from what `df_find_search_notice_facts` counts in the background; unknown scopes in
  [model_search.c](../src/model_search.c). The first read's line in [view_items.c](../src/view_items.c) and
  `collection_read` in [app_settings.h](../src/app_settings.h).
- [view_explore.c](../src/view_explore.c) and [view_explore.h](../src/view_explore.h): Explore's globe, calendar and
  timeline, its links for the keyboard, and the searches its parts open, which [model_explore.c](../src/model_explore.c)
  makes from the predicates that counted them, with the timeline's range and older years and the calendar's dates that
  come back. The lens last chosen is `explore` in [app_settings.h](../src/app_settings.h); a person's years are in
  [view_explore.c](../src/view_explore.c), its scope kept in the history's entry in [model.c](../src/model.c); what each
  item is to them, their companions and a face a year are gathered in [model_index.c](../src/model_index.c) and counted
  in [model_explore.c](../src/model_explore.c).
- [app.c](../src/app.c) and [app_toolbar.c](../src/app_toolbar.c): the title bar and status
  bar, and the commands each view declares for them in [ui_view.h](../src/ui_view.h).
- [app.c](../src/app.c): the views it sets in the window's slots, which Tab visits in turn through libdesktop;
  [ui_view.c](../src/ui_view.c) and [ui_view.h](../src/ui_view.h): the parts the keyboard finds among a view's drawn
  elements, and `df_step_keyboard_part`, which steps between them.
- [view_import.c](../src/view_import.c), [view_sync.c](../src/view_sync.c),
  [view_rename.c](../src/view_rename.c), and [view_batch.c](../src/view_batch.c): guided
  operations, and [view_list.h](../src/view_list.h) the review list they share. Name templates are
  `df_replace_tokens` in [model_property.c](../src/model_property.c). Import without the window is
  [app_import_batch.c](../src/app_import_batch.c).
- [view_edit.c](../src/view_edit.c): Edit's photo draft, and a video's or a sound file's, which
  [av_format_convert.c](../src/av_format_convert.c)'s `df_av_remux` copies in the formats `df_av_edit_muxer` names.
- [av_sid.c](../src/av_sid.c) and [ui_sid.c](../src/ui_sid.c), [av_tracker.c](../src/av_tracker.c) and
  [ui_tracker.c](../src/ui_tracker.c), and [ui_c64.c](../src/ui_c64.c): SID tunes, tracker modules and Commodore 64
  files, with their monitors, listing and cartridge. How long a tune lasts and its render are lib64's SID library,
  `lib64::sid`, and a listing is its `c64_list_media`, which ImageWalker shares; the length found is kept as the item's
  duration by `df_index_state_save_sid_tune_length` in [model_index_scan.c](../src/model_index_scan.c), called from
  [model.c](../src/model.c) once the render has found it; [av_subtitle.c](../src/av_subtitle.c): which subtitles pair
  with a video and show.
- [view_selector.c](../src/view_selector.c): the selector strip under a task view and the marks on
  its scroll bar. What a task's strip offers is in [model.c](../src/model.c) and [view_locate.c](../src/view_locate.c);
  whether a view shows the strip at all is in [app.c](../src/app.c).
- [app_util.c](../src/app_util.c): file effects, collisions and the copies made to share;
  [platform_media_shell.h](../src/platform_media_shell.h): `df_platform_can_share_files`, `df_share_files` and
  `df_platform_can_send_mail`; [app.c](../src/app.c): Delete's confirmation, asking libdesktop's `sys_trash_can` whether
  the files can be recycled and deleting through `pf_shell_delete_items`, and handing a file to the open window.
- [model.c](../src/model.c): the session's recent changes, recorded by `df_view_state_record_change` from the batch
  write in [model_selection.c](../src/model_selection.c) and from each operation that changes files.
- [view_tag_review.c](../src/view_tag_review.c): Tags reviewing a tag renamed or removed everywhere, opened from
  a tag row's menu ([app_sidebar.h](../src/app_sidebar.h)) through [app.c](../src/app.c), and the undo reopened
  from Recent changes; [model_bulk_change.c](../src/model_bulk_change.c): a bulk change, the read before each of
  its writes, and `df_view_state_run_bulk_change` and `df_view_state_undo_bulk_change`.
- [view_locate.c](../src/view_locate.c): Locate's Places from nearby photos, whose places
  [app.c](../src/app.c) reopens for Undo too.
- [view_tags.c](../src/view_tags.c): completing a tag typed in Tags, and the new name of a tag renamed everywhere,
  from `df_collection_tag_vocabulary`.
- [app_search.c](../src/app_search.c): the folders Copy to folder and Move to folder offer and their order
  (`df_destination_completer_search`); [app_dialogs.c](../src/app_dialogs.c): their dialog and Open with's.
- [model.c](../src/model.c): what leaving Items and Fullscreen stops - a Slideshow and what plays.
  [model_items.c](../src/model_items.c) holds each sort's direction and its group keys; a folder's copies are counted
  there, and the search that opens them is `resolve_copy_groups` in [model_index.c](../src/model_index.c).
- [app_settings.c](../src/app_settings.c): durable preferences and diagnostics settings, and
  [view_options.c](../src/view_options.c) the Options view that edits them.
- [app_sidebar.h](../src/app_sidebar.h) and [app_sidebar.c](../src/app_sidebar.c): the sidebar - its favorites
  and their headings, the history calendar (`df_render_calendar_chart`), and its globe, which
  [locations](locations.md#map-and-globe) describes.