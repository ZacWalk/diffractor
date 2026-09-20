# Movie mixer

Movie mixer assembles an ordered list of photos, videos, audio files and screens of text into one MP4 video, or a
[YouTube Short](#youtube-shorts): ordering, trims, how long a photo or a screen shows, a caption on any clip, a sound
file a project can name to play in place of a clip's own sound, preview, a plain-text project file a person or an agent
can write, rendering, and rendering without a window. Every pair of neighbouring items crossfades and the movie fades in
from black and out to it, with nothing to set.

## 1. Behaviour contract

Movie receives photos, videos and audio files from the complete visibly selected set in listing order. The timeline then
becomes an independent ordered document. Rendering writes one MP4 destination - or, for a Short asked to, one MP4 per
item into a chosen folder - and Save project writes one `.dfv` project; source media is never modified, moved or
deleted. Failed or cancelled writes preserve an existing destination, and timeline edits are undoable during the
session.

## 2. Entry and document lifecycle

**Movie mixer** is a task view. Its command is offered in Items and Media when the visible selection contains at least
one photo, video or audio file, or when Movie's timeline has items to return to.

Entering Movie with a selection that differs from the one its timeline was built from, in its items or their listing
order, builds a new timeline from it in listing order. Entering with the same selection, or with none, returns to the
timeline left behind, including edits that were saved and a project that was opened or saved empty; a project opened in
Movie answers to the selection the timeline it replaced was built from.

Leaving Movie settles unsaved edits. When the timeline has changed since it was built, opened or saved, Close, Items and
Escape offer to save the project, to discard the timeline with Close without saving, or to cancel. An edited timeline that has had every item
removed is still unsaved work; a pristine empty timeline is not. Saving writes a valid project, including one with no
items, and leaves once the project is written; throwing the timeline away empties it; Cancel stays with the draft and
its undo history. A cancelled or failed save never counts as permission to discard the timeline. A running render is
asked about first. Open and quitting while Movie is open ask the same question before the timeline is replaced or lost.

Only a change is an edit. Undoing back to the state last built, opened or saved leaves nothing to ask about, and a
handle pressed and released in place, or a slider dragged back to where it began, changes nothing. The probe filling in
a clip's measured length and size is not an edit either, and nor is Movie hearing whether a clip opens quietly.

Project Open, Save and Relink perform file access on workers. Save writes a sibling temporary file and replaces the
destination only after the complete project has been written. It refuses the name of a source clip or its sound file.
Edits made while a save is running, including an Undo, remain marked as unsaved. Saving does not wait for a running
render. Open keeps the current timeline and undo history until the replacement is ready, even after Close without
saving. If you make further unsaved edits while the file opens, Movie asks again before replacing them.

## 3. View and timeline

The view contains the shared top bar, a fitted preview, movie transport and scrubber, a one-row horizontal timeline, and
a right-hand controls panel.

Timeline tiles have equal width and play left to right. A clip's tile shows its thumbnail, retained duration, trim
state, missing-source state and playback position, and the first line of its caption on a dark band across the foot of
the picture. A text screen's tile is black with its words, or with "Text screen" dimmed while it has none. The timeline
scrolls horizontally without growing vertically: by its scroll bar, by either wheel axis or a touchpad, and by holding a
dragged block near either end.

Selection, focus and playback are separate:

- Filled tiles are selected and receive timeline commands, filled as a selection is in every list.
- One ringed tile is focused and supplies the item controls: the ring that shows where the keyboard is.
- A bar at the tile foot shows the playhead, under the item playing from its own start: during a crossfade, the incoming
  one.

Plain click selects and focuses one item. Ctrl+click toggles membership without allowing an empty selection. Shift+click
selects from the anchor, and Ctrl+Shift+click adds that run to the selection. Pressing an already selected tile moves
focus without collapsing the selected block, so dragging moves the complete selection. A block keeps its internal order
and focus, and a no-op drop creates no undo entry. Escape during a drag drops nothing: the block, a trim handle or the
scrubber returns to where it was pressed, and Movie stays open.

The keys move along the timeline as along any list. Left and Right step a clip - while the movie plays, the transport's
skip - Page Up and Page Down a strip's width of clips, and Home and End to either end; Shift takes in the clips from the
anchor and Ctrl with Shift adds them, Ctrl moves the focus alone, and Ctrl+Space puts the focused clip in the selection
or takes it out. Space plays, as it does media everywhere. Delete removes the selected items. Ctrl+Z undoes the last
edit, including all the files added in one drop.

Files dropped on the timeline insert at the displayed boundary; files dropped elsewhere append. While files dragged from
another application are over the strip, the boundary they would insert at is drawn, as it is for a block dragged within
the strip. Photos, videos and audio files are accepted, from a drop, a selection or Add files alike, and other files are
ignored. Add text screen puts an empty screen after the focused item, or first in an empty movie, focuses it, and puts
the cursor in its text box. Every change to the timeline is undoable. One Add, drop or Relink is one undo step
regardless of how many files it carries, and one drag of a slider, or one length typed into it, is one undo step however
many values it passes through. So is a run of typing in one item's text; typing that ends where it began is no edit, and
typing in another item's text starts a step of its own.

## 4. Preview and item controls

The preview and renderer use the same timeline timing and composition decision. Frames are fitted into the movie's
frame, never stretched or cropped, and unused canvas area is black, or in a Short the picture's own
[backdrop](#youtube-shorts). Transparent parts of a photo show the black canvas or the Short's backdrop. Hidden
colours do not contribute to the blur. Every source is used upright: a photo's Exif orientation and a video's
rotation are applied where its frame is made, so the strip, preview, output dimensions and rendered file agree.
A crossfade holds both
contributing items and mixes them with the same weights it gives their sound, except where [Sound](#sound) keeps one up.

The movie transport provides previous item, play/pause, next item, elapsed time, total time and a whole-movie scrubber.
Selecting an item parks the preview on its first retained frame and stops movie playback, and Movie opened at the start
of the movie, which fades in from black, parks on the focused item the same way; while the movie plays, previous and
next instead count from the item the playhead is in, not the focus, and carry playback on from the start of the item
they reach. An item is the one playing from its own start, so during a crossfade the incoming one is the one counted
from. Starting movie playback or clip playback stops the other, and a clip whose source cannot be opened stops the clip
player rather than leaving it playing a still picture.

The panel shows instructions while the timeline is empty. Once it has items, the panel makes room for editing, keeping
warnings about unreadable project lines and missing sources. Its Movie section offers YouTube Short (9:16, up to three
minutes), which makes the movie a [Short](#youtube-shorts) and is undone as any
edit is, and states the output: the derived dimensions, frame rate, length and approximate size, and for a Short whether
it fades out at three minutes or ends where its tune starts again. The focused item's section names it, gives its place
in the movie, where it starts and the shape it is drawn in, and offers what that kind of item has:

- A video, or an audio file: in and out points, a two-handle range scrubber, retained-region playback, endpoint frames,
  an audio-level track and Reset.
- A video: Stabilize, which marks the clip to be stabilized, as `s` in its [project file](#6-project-files). The render
  does not stabilize, and the box's label says so.
- A photo: its frame, and how long it shows.
- A text screen: how long it shows, and its words.
- Every clip: its caption.

Drag the slider or type a length in the box beside it, in seconds from 0.1 to 60.0. Use a decimal point. A length shown
rounded, such as a project's 4.25 s, keeps its exact value until the user changes it. A text box takes several lines,
and Return starts a new one. What is typed is the document's at once, so the strip and the preview show it as it is
typed: the preview parks on the item, a screen as the movie shows it and a clip with its caption. The controls always
show the document's values, including after Undo, Open or a change of focus. After adding, moving or removing items
or undoing an edit, the preview and panel follow the focused item.

Pressing a trim handle stops playback. The out-point preview shows the last retained frame, one of the clip's own frames
before the out point. While a handle is dragged the preview follows it, and once the pointer rests the preview shows the
frame at the handle, not one near it. Handles drawn on one point are told apart by which can still move.

Playing preview video uses two persistent frame sessions, bound to clip identity and opened ahead of a crossfade. Photo
and parked frames come from the bounded frame cache, and each preview slot keeps the frame it is showing, so the two
photos of a crossfade stay drawn however large the preview. A text screen is drawn whole at the size the preview shows
it, and the last two are kept. A parked frame is the source frame at the playhead, to half a frame of the clip's own.
The playing preview is composed at the movie's own frames, as the render composes them, so the view repaints when the
playhead reaches another one rather than on every tick of the display; the clip player repaints when its session
presents a new frame. Preview audio is decoded off the UI thread in bounded windows of each contributing clip's retained
interval, held by source window so a crossfade's incoming clip keeps its sound, and read ahead of the playhead. It is
mixed at the endpoint rate and the user's media volume into an endpoint ring long enough to outlast the UI tick that
refills it. When playback starts or jumps, the picture waits briefly for its sound so the two begin together; a window
still unread after that plays as silence rather than stalling, and sound that falls behind the picture restarts at the
playhead. A seek discards queued sound from the old position.

### Audio clips

An audio file has no picture of its own, so its clip shows the file as Diffractor plays it, on a landscape 1920 x 1080
frame, or an upright 1080 x 1920 one in a Short, at the movie's frame rate under the file's title and who made it: a SID
tune's or a tracker module's monitor, following the music, or the visualizer's bars beside the file's cover art, as
large as the frame holds. The monitor is laid out for the frame by the stack's own rules, so a SID monitor on a
landscape frame has the width to stand its output over its filter beside the register grid, and in a Short it stacks its
voices beside the grid ([below](#youtube-shorts)); either way it shows nothing to press: no tune selector, mute, solo or
Follow. A tracker's pattern scrolls smoothly through its bar in step with the sound. The frames are drawn by the
software renderer, the same for the strip, the preview and the render on any machine, so the glass Direct3D gives the
bars in the Media view is not in a movie. A SID file holds several tunes, and its clip plays one: the tune its file
starts on until the panel's Track chips, under the trim, choose another, which the clip then plays whole, for the length
the Media view finds for it: to its end, faded where it repeats, or three minutes. The tile names the tune where the
file holds more than one, and the project keeps it. Its clip trims, plays and sounds as a video's does, and the clip
player hears the file through the ordinary player.

## 5. Text, crossfades and sound

Movie has one setting, [YouTube Short](#youtube-shorts), which the project keeps. Every rule below is fixed, so a
project means the same movie wherever it is rendered.

### Text screens and captions

A text screen is its words on near black - a tenth of the way from black to white, dark enough to read as black while
the shadow under the words still shows, faintly - for its own length: five seconds when it is added. A movie usually
opens and closes on one, and can have one anywhere between. A screen with no words is black.

A caption belongs to a clip. It appears once the crossfade bringing its clip in has finished, so the words arrive with
their picture, and shows for as long as it takes to read: two seconds to notice it, then fifteen characters a second,
never less than three seconds nor more than twelve. Characters are counted rather than bytes, so accented text reads no
slower. A caption longer than its clip runs on over the clips after it until the next caption begins, a text screen
begins or the movie ends, so two captions never show at once and none shows over a screen. A caption fades in and out
over half a second, or a third of its length when that is shorter. An item holds at most 2,000 bytes of text.

Text is white Segoe UI over a soft black shadow - a copy of its letters blurred wide behind them and cast in no
direction, so the words stand off a bright picture without an edge drawn round them - wrapped within 84% of the frame's
width and sized to the frame's shorter side, so a portrait movie's text reads as well as a landscape one's. The shadow
spreads with the text's size, so it is the same at any frame size. A screen's words are bold, a twelfth of that side,
and centred in the frame. A caption is a twentieth, centred across the foot of the frame, 6% above its bottom edge. Text
too large for 84% of the frame's width and 90% of its height is set smaller until it fits, so no line is cut off. A
caption is drawn over the pictures and under the movie's fades. The preview lays text out on the movie's frame fitted
into the preview, as the render does on the full frame, and draws it at the preview's size.

### Crossfades and fades

Every pair of neighbouring items crossfades for one second, held to half the shorter of the two, so an item is never
eaten by the crossfades on both of its sides. A text screen crossfades as a photo does. The movie fades in from black
and out to black over the same second, picture and sound.

### Sound

The sound of a clip going out normally fades as its picture does, while the next one's fades in. When the item coming in
has no sound worth hearing, the clip going out keeps its sound at full volume to its own end, so words said as the
crossfade begins are heard, and lets go over its last 50 milliseconds rather than stopping dead. An item has no sound
worth hearing when it is a photo or a text screen with no sound file, a clip whose source or sound file is gone, or a
clip nearly silent where it comes in: its first second, all a crossfade mixes, at or below about -40 dBFS RMS. A video
with no sound track is silent.

A clip may carry a sound file, which only a [project file](#6-project-files) names: an audio file, or a video for its
sound. It plays in place of the clip's own sound, which is then not heard, from the sound file's start as the clip
begins, whatever the clip's in point, for as long as the clip shows: a shorter one falls silent and a longer one is cut
where the clip ends. In every other way it is the clip's sound. A crossfade fades it as it would the clip's own, a photo
or an audio clip may carry one as a video may, and one that opens on a nearly silent second counts as no sound worth
hearing, so a narration that starts a second in is heard whole, and the clip before it keeps its own sound to its end.
The preview and the render play it; the clip player in the panel plays the clip's own source.

Movie hears a clip's opening the first time it needs to: the preview from the first window of the clip's sound it reads,
and the render, which trusts nothing the preview heard, when a crossfade first reaches the clip. Until then the clip
counts as having sound. A trim that moves its in point makes it unknown again, and so does a relinked file, a sound file
probed again, or another of a SID file's tunes. There is no music track: an audio file is a clip of its own, with its
picture.

## 6. Project files

A project is a `.dfv` file: UTF-8 text, one item per line in the order they play, so a person can read it and an agent
can write it. Open and Save offer only `.dfv` projects. A saved project may have no items.

```text
# Diffractor video: one item per line, played in order.
t 4 'Hiking to Everest\nOctober 2019'
c 12.5-31 2019/kathmandu.mp4 'Kathmandu'
s 1:02-1:20.5 "2019/day 3/climb.mp4"
c -6 2019/lukla.jpg 'The airstrip at Lukla' !narration/lukla.wav
c #3 music/commando.sid
t 3 'The End'
```

Each line is one of:

- `t <length> ['<text>']`: a text screen showing its text for the length.
- `c <part> <file> ['<caption>'] [!<sound file>]`: a clip of the file, with its caption if it has one, and the sound
  file it plays in place of its own sound if it names one.
- `s <part> <file> ['<caption>'] [!<sound file>]`: the same clip, marked to be stabilized.
- `short`: the word alone on its line, which makes the movie a [YouTube Short](#youtube-shorts). Save writes it after
  the comments at the top.

Blank lines and lines starting with `#` are comments. Spaces around a line are ignored, the letter may be either case,
and a UTF-8 byte order mark and Windows line ends are accepted.

A part is `<from>-<to>`, either of which may be left out, and may end in `#<track>` to play one of a SID file's tunes:
`#3` alone is the whole of tune 3, and `-` alone the whole file. A time is seconds (`83.5`), minutes and seconds
(`1:23.5`) or hours, minutes and seconds (`1:01:23.5`); only its last part has a fraction, and the parts after the first
are under 60. A video or audio clip runs from `from`, or its start, to `to`, or its end, so an untrimmed clip follows
its source whatever length it turns out to be. A photo shows for the part's length, so `-6` is six seconds, and for four
seconds with no `to`.

Fields are separated by spaces, and one with a space in it is quoted. A `"double-quoted"` field is everything to the
next double quote as it stands, which suits a path. A `'single-quoted'` field reads `\n` as a new line, and `\'`, `\"`
and `\\` as the character; any other backslash is itself. A closing quote is followed by a space or the end of the line.

A field starting with `!` names a clip's sound file, as `!narration.wav`, or quoted straight after the `!` when its path
has a space, as `!"voice over.wav"`. It comes after the clip's file, before or after its caption, at most once, and a
text screen takes none, so a caption that starts with `!` is quoted.

A file is a full path, or a path relative to the project's folder; either `/` or `\` separates its names. Save writes a
source beneath the project's folder relative to it, with `/`, so the two move together, and any other source in full; a
sound file is written the same way, after the caption, and a file whose name starts with `!` is quoted. It writes times
to the millisecond, leaves out an in point at the start and an out point at the end, and puts text in single quotes.

A photo's or a screen's length is held to between a tenth of a second and a minute. A line Movie cannot use is skipped:
Open states how many in the panel, and the command line names each with its number and the reason, and renders nothing.
An empty file is not a project, and nor is one with lines of which Movie could use none; a file of comments alone is an
empty project.

Newly opened clips are unresolved until an asynchronous probe supplies type, dimensions, duration and frame rate. A
source confirmed missing remains in the timeline with its trim and an error marker, and is saved as it was written. A
sound file is probed too: one missing, or with no sound to play, keeps its clip from rendering, is counted among the
clips that cannot find their source files, and is saved as it was written. Relink missing files checks a chosen folder
for matching names, updates every match together, and probes the replacements before clamping trims; it does not look
for sound files.

## 7. Rendering

Render is shown only when the running platform provides an encoder. Each platform's `df_can_write_movies` looks for its
encoders once and keeps the answer; a worker asks first, at startup, because asking starts Windows' media framework, and
the commands are refreshed when it answers. Render is enabled only when every clip has been probed, exists, has a
positive retained duration and has decodable dimensions, and every sound file a clip names has been found with sound to
play; a text screen needs no source. Render is the task's own command, so it ends the status bar and is the last of
Movie's commands to give way when the bar is short. While a render runs, the timeline it works from takes no edits:
adding, removing, opening, relinking, reordering, a drop of files, Delete and Undo all wait for it, while the timeline
can still be looked through.

Output is derived without asking for codec settings:

- Dimensions come from the shape most of the movie is in, by how long each clip shows, and the largest video of that
  shape; a photo-only movie uses its photos the same way. Each source is measured upright, and an audio clip counts as a
  video of its 1920 x 1080 frame. So one 4:3 clip does not put black bars round every 16:9 one, nor does one portrait
  clip stand a landscape movie up. A text screen has no size of its own and is drawn on the frame the clips make; a
  movie of text screens alone is 1920 x 1080.
- Dimensions are fitted within HD, 1920 x 1080 or 1080 x 1920 for a portrait movie, and rounded down to even values. 4K
  sources are scaled down: a few 4K clips among HD ones would otherwise make the whole movie 4K, several times the file
  for detail the HD clips do not have.
- Frame rate is 24, 25 or 30 fps, whichever most of the movie's video was filmed for, by how long each clip shows; an
  even split goes to the faster rate. Each clip counts for the rate its footage divides into evenly - 60 and 15 fps
  count as 30, 50 as 25 and 48 as 24 - so only footage filmed for another of the three has frames repeated or dropped
  unevenly. A video's rate is the one its frames come at: a phone's variable-rate video declares 60 or 120 while its
  frames average 30, and counts as 30. An audio clip counts as 30 fps, and a movie of photos and text screens alone is
  made at 30.
- A [Short](#youtube-shorts) is 1080 x 1920 whatever its sources, at 60, 50, 30, 25 or 24 fps: the rate most of what
  moves in it plays best at, by how long each item shows. A video counts for the rate its footage divides into evenly,
  nearest its own; a PAL SID tune and a tracker module for 50, as their pictures move; an NTSC tune for 60; and another
  audio file for 30. A Short of photos and text screens alone is made at 30.
- Audio is 48 kHz stereo, and video bitrate follows output size and rate. An audio track is written whenever the
  timeline holds a video, an audio file or a clip with a sound file, whether or not any of those videos carries sound.

Windows writes H.264 video and AAC audio in MP4 through Media Foundation. The encoders are the system's to supply rather
than Diffractor's to ship: H.264 and AAC carry patent licences that a vendored encoder would oblige Diffractor to hold,
and they are Windows components that an N edition can lack, so whether a movie can be written is the machine's answer,
not the build's. This is why `df_can_write_movies` exists at all, why Windows' FFmpeg is configured without encoders,
and why Render is absent rather than dimmed where there is no writer.

Linux has no system encoder to ask, so its own FFmpeg writes the movie: AV1 from libaom - the encoder libfiles builds
for AVIF - and AAC from FFmpeg's own encoder, in an MP4, under the licences [third-party](third-party.md#licensing)
states. Render is offered because that FFmpeg has both and MP4, which the probe finds by asking it. Both platforms are
written through one seam, `df_create_movie_writer`, so nothing above it knows which writer it has, and each writer keeps
the one contract of `df_movie_writer_ops`: a movie is at its path only once `close` has finished it, a writer abandoned
or destroyed unfinished leaves none, and a failure's reason is in `last_error`.

Linux's writer makes 8-bit 4:2:0 AV1 from the frame's RGB, converted as BT.709 limited range and tagged so, at the
bitrate the output asks for - Movie's own 0.10 bits a pixel a frame where a request asks for none - with a key frame at
least every two seconds. libaom runs in its real-time usage, one pass and no lookahead, so a frame is out as it goes in
and a render is the size its panel said. Its speed follows the pixels a second, 7 up to 720p30, 8 up to 1080p30, 9 up to
1080 x 1920 at 60 and 10 above, across at most 16 threads, with row-based threading and tile columns as the threads and
the width allow. The conversion is on the caller's thread and the encoding on a worker of the writer's own, which the
caller may run up to four pictures ahead of: the next frame is composed while libaom encodes the last, a render's memory
is the same whichever of the two is slower, and a failure the worker finds is the answer of the next write, or of
`close`. Sound is AAC at the audio bitrate asked, converted from the 16-bit samples to the planar floats FFmpeg's
encoder takes and cut into its frames. The MP4 has its index first, so it plays while it is still being uploaded. The
times a caller gives are kept: a frame later than the next shows the one before it until then, and a gap in the sound is
silence. A frame that does not come after the last is refused, sound that overlaps what is written loses the overlap,
and a frame or a sound more than a minute after the one before is refused. The screen recorder
([mcp](mcp.md#7-tutorial-videos)) writes through the same seam.

The render worker receives an immutable project snapshot, precomputes item timing once, walks frames in order and uses
CPU surfaces independent of the display device: a driver update or a device-removed reset mid-render would otherwise
destroy an hour of work. It retains at most the two frame decoders, two bounded audio chunks and two text screens needed
by a crossfade, and hands frames to the encoder only as fast as the encoder takes them, so a render's memory stays
bounded whether composing or encoding is the slower side. A chunk of sound is kept by the file it comes from, apart from
the picture beside it, so a sound file is read on its own and asking for a clip's sound never opens its picture.

The output is staged in the destination folder. Any missing or undecodable contributing frame fails the render instead
of writing black. A clip whose sound outlasts its picture, as camera files often do, holds its last frame to its end,
because that frame is the nearest one the source has. Cancel abandons the writer and is checked again after encoder
finalization; the staged file replaces the destination only after successful completion. A failure is reported as a
translated reason; the encoder's own diagnostic text goes to the log.

### YouTube Shorts

YouTube takes a vertical or square video of three minutes or less as a Short. The Movie section's YouTube Short check
makes the movie one, and the project keeps it, as `short` in its [file](#6-project-files). A Short:

- is upright HD, at the frame rate [above](#7-rendering);
- ends by 2:59.5, half a second inside YouTube's limit so the encoder's rounding cannot carry it over, fading out there
  as a movie fades out at its end. The panel says how long its items run when they run longer, and nothing after the cut
  is rendered;
- of one SID tune that repeats within that, played as itself from its start to at least where it starts again, ends
  there, with no fade in or out, so YouTube's loop joins it seamlessly; the panel says so;
- stands a picture of another shape whole in the middle of the frame, over a blurred, darkened copy of itself that fills
  it, rather than between black bars;
- draws an audio clip upright, filling the frame inside a margin of 2.5% of its width - the file's title and byline 30%
  larger than a movie's, where they fit its width, and a SID tune's monitor as large as the frame's height holds, its
  voices stacked, all one width, beside the register grid, which stands as tall as them with a column for each voice,
  and its output and filter across the frame below them - and YouTube lays its title, channel, progress bar and buttons
  over that picture as it does over a video's;
- keeps the movie's own words clear of those: wrapped within 76% of the frame's width, away from the buttons down its
  right edge; a caption 23% above its bottom edge, over the bottom fifth where YouTube's title, channel and progress bar
  are; and a screen's words centred in its upper four fifths.

When a Short has more than one item that is not a text screen, the panel offers Render each item as its own Short. It
asks for a folder and renders each of those items alone, with its caption, as a Short into it - a SID tune that repeats
as a seamless loop - one after another, and leaves the text screens out. Each is named for what it plays: a SID tune's
title and author from its header, with the tune's number where the file holds several, or a file's title and artist
tags, as `Title - Author.mp4`; a file with no title keeps its own name. A name already in the folder, or made earlier in
the run, gains ` (2)`, ` (3)` and so on, so nothing is overwritten. A run cancelled or failed part way keeps the Shorts
it made, says how many, and names the one it failed on.

## 8. Ownership and limits

Timeline and view state are UI-thread-owned. Workers consume detached paths and clip snapshots and publish complete
results through the UI queue with generation, revision, path and trim currency checks. The audio-level track reads the
focused clip's whole source on a worker apart from the one that probes, opens and saves; that read is cancelled when
focus moves to another clip or Movie lets its sources go. Paint performs no file, database, decode or network work. An
audio clip's frames are drawn on whichever worker asks for them - the render queue for the strip and the preview, the
render's own worker - into a display and a monitor made for that clip, which no view shares and one thread at a time
draws; a SID tune's render is shared by every reader of the clip's pictures and sound, and its reads are its own to
serialise.

Movie intentionally has one video track, one crossfade for every join and one fade at each end, text only as screens on
near black and a caption on each clip, in one style with no animation but its fade, no music or narration track under
several clips - an audio file is a clip of its own, with its picture, and a clip's sound file plays only while that clip
shows - no sound file set from the panel, no speed control, no per-clip volume, no pan-and-zoom, no color grading, no
stabilization, no setting but YouTube Short, no redo, no output larger than HD, nothing faster than 30 fps but a Short,
which goes to 60, and no choice of codec: H.264 on Windows and AV1 on Linux, in an MP4 either way. Rendering is
unavailable where the system has no movie writer.

## 9. Checking and rendering without the window

The `movie_check` and `movie_render` tools check and render projects without opening a window, so an agent that writes a
`.dfv` can make its movie - in an agent session, or called once from the command line with `-tool:` ([mcp](mcp.md)).
Each takes the full path of one project or of a folder, as `projects`, whose projects are the `.dfv` files directly
inside it. In a session the work runs on the agent's own thread, beside the window; no source or project is ever
modified.

`movie_check` reads each project and probes its sources and sound files, and writes nothing. It reports each line that
could not be read, with its number and why; how many videos, photos, audio files and text screens the movie holds, how
long it is and the output it would make, and whether it is a YouTube Short - one whose items run past three minutes with
a warning that it is cut there; where each text screen starts; how many clips carry a caption and how many are marked to
stabilize; which sources and sound files are missing or unreadable; each clip whose part starts at or past the end of
its source, so plays nothing; and each sound file longer than its clip, which the clip cuts short.

`movie_render` reports the same, then renders each project to its name with `.mp4`, beside it or into the `output`
folder. The movie is staged and published as Render's output is, and a render stopped leaves none. An existing movie is
skipped unless `overwrite` is given, and one run never writes the same file twice. A project with a line that could not
be read is not rendered, since that line is part of the movie its writer meant. If memory is unavailable, reading fails
rather than accepting a project with text or clips missing. Nor is one with a clip it cannot play, a
clip whose sound file cannot be played among them, unless `skip_missing` is given; that renders the items that remain
and reports how many were left out, but not the text screens of a project whose every clip was left out.

Each answers with the lines a person reads and the same as a JSON report: each project's outcome - ready, rendered,
skipped or failed - and why, each line it could not read, what the movie holds and how long it runs, the sources and
sound files missing or unreadable, and the movie written. The check succeeds only when every project ends ready to
render, or rendered; a movie skipped because it already exists is not a failure. Existing destinations are skipped
before the project or its sources are read. Without `overwrite`, publication also refuses a destination that appears
while the operation runs.

## Where this lives

The timeline, timing (`df_calc_movie_timing`), captions and sound rules, output derivation (`df_derive_movie_output`),
the `.dfv` reader and writer (`df_read_dfv`, `df_write_dfv`), and the decision entering Movie makes about the timeline
it holds are in [model_movie.h](../src/model_movie.h) and [model_movie.c](../src/model_movie.c).

The task view, timeline controls, preview, the drawing of text screens and captions, project workflows, and the source
and sound-file probes (`df_probe_movie_source`, `df_probe_movie_sound`) and render (`df_render_movie_to_file`) the
command line shares are in [view_movie.h](../src/view_movie.h) and [view_movie.c](../src/view_movie.c); an audio clip's
frames, length and sound are in [view_movie_audio.h](../src/view_movie_audio.h) and
[view_movie_audio.c](../src/view_movie_audio.c). Movie's state kept between visits, `df_movie_view_state`, is in
[model.h](../src/model.h); entry, shutdown, the startup probe for a writer and command availability are in
[app.c](../src/app.c) and [app_commands.c](../src/app_commands.c).

Checking and rendering without the window is `df_run_movie_batch` and its report, in
[app_movie_batch.h](../src/app_movie_batch.h) and [app_movie_batch.c](../src/app_movie_batch.c), and the `movie_check`
and `movie_render` tools that run it are in [app_mcp_tools.c](../src/app_mcp_tools.c).

Frame and audio extraction are in [av_format.h](../src/av_format.h), [av_format.c](../src/av_format.c) and
[av_player.h](../src/av_player.h). The audio endpoint the preview mixes into is libdesktop's
`libdesktop/platform/audio.h` ([platform](../../libdesktop/docs/platform.md)). The seam every render and recording is
written through, `df_movie_writer` with `df_create_movie_writer` and `df_can_write_movies`, and FFmpeg's writer behind
it on Linux, are in [av_movie_writer.h](../src/av_movie_writer.h) and [av_movie_writer.c](../src/av_movie_writer.c).
Each platform's answer is in [platform_win_movie_writer.c](../src/platform_win_movie_writer.c), Media Foundation's sink
writer, and [platform_linux_app.c](../src/platform_linux_app.c), which hands both calls to FFmpeg's writer. Linux's
encoders are configured in [FFmpeg.cmake](../../libfiles/cmake/media/FFmpeg.cmake); Windows' FFmpeg, built by
[ffmpeg_msvc.cmake](../../libfiles/cmake/media/ffmpeg_msvc.cmake), has none.

Tests are in [test_movie.c](../tests/test_movie.c), [test_view.c](../tests/test_view.c) and
[test_view_3.c](../tests/test_view_3.c) for the view and the drawing of audio clips and text,
[test_av.c](../tests/test_av.c) and [test_av_2.c](../tests/test_av_2.c) for the frames and sound Movie reads,
[test_platform_linux.c](../tests/test_platform_linux.c) for FFmpeg's writer and, for rendering, checking and rendering
without the window and its report, [test_app_3.c](../tests/test_app_3.c).
