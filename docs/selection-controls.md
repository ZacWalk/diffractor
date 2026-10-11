# Selection Controls

This document owns the selection panel - its forms, their content and order, and how they fit the pane - and the
stack of panels it heads in Items and Fullscreen. [Product design](product.md) owns selection and command targeting;
the source owns exact APIs.

## Forms

The selected set decides one form:

| Form | Selection | Purpose |
| --- | --- | --- |
| Singular media | One picture, video or sound | Identify, view, grade, edit and inspect the item |
| Singular file | One other file | Identify the file and offer its file actions |
| Comparison | Two files that compare | Set the two side by side, fact by fact |
| Selection summary | Any other selection that is not empty | Describe the set and offer its batch actions |

Media is a file with the picture trait or the audio and video trait, SID tunes and tracker modules among the sounds;
a media file that cannot be opened keeps the media form, without Play. Other files are archives, documents, and
Commodore 64 disks, tapes, programs and cartridges. A folder, even alone, gives the summary, as do two files that do
not compare and any three items or more. An empty selection shows no panel.

Comparison is like with like, decided from stable traits alone. Both files are pictures, both are videos Diffractor
previews, or both are sounds; any two sounds compare.

In Items the panel is headed by its form: Comparing two files, N items selected, or one item's name - a media file's
metadata title, else its file name without the extension, and another file's file name. A single photo, video or sound
uses the same heading in Fullscreen.

## Singular Media

In Items the panel holds, from the top:

1. Play, elapsed time, timeline, total time and Playback options in one row where the item plays.
   Hovering over a video timeline reserves a compact frame above the scrubber while the preview loads.
   The time stays in place when the picture arrives. Audio shows the time alone.
   Two videos compared show the times and timeline without Play and its menu button. The two frames share a
   fitted area reserved before either arrives, so seeking does not move the timeline.
2. The title row keeps the item's name on the left and the last group of buttons on the right when they share a line.
   The viewing buttons come first. Play and Playback options stay on the playback row and are not repeated here.
   They are Slideshow, Pin, showing items rotated where an orientation other
   than upright is recorded, scaling items up, and Fullscreen.
3. The [grading](#grading-controls), then Rotate anticlockwise, Rotate clockwise, Edit, Open and Tools. These
   follow on the title row where they fit. Each group wraps to the next line as needed.
4. A rule, where there are both buttons and facts.
5. The facts.

The description panel and the Metadata panel follow it. The other forms use the same panel without what they lack; a
comparison adds its actions and its table.

A hidden command has no button, and an unavailable one is disabled. Buttons show their icons alone, but for Open and
Tools; Open, Tools, Playback and Rate or Label open their menus at the button.

The facts come in groups, each led by its icon:

- the file name, the date, On this day and the size;
- the picture: its pixels, with a video's resolution name or a still's megapixels above 0.9, then the video codec,
  pixel format, bitrate, frame rate, HDR kind and colour profile;
- the sound: sample rate, sample type, channels and audio codec;
- the camera: model, exposure, f-number, ISO, focal length and lens;
- the album: album, show, year and genre;
- the artist: artist and album artist;
- the retro game: system and game;
- the copyright: notice, creator, credit, source and URL;
- the people;
- the location: Add location, the place, state and country, and Show in Explore;
- the tags;
- Description, muted, where the item has none.

Missing or inapplicable groups consume no space. A group joins the line before it where it fits there whole, and
wraps within itself, indented past its icon. A fact shows its value, and an empty one its label, muted. A fact that
is a link is drawn in the link colour and runs its search on a click; Add location and Show in Explore run their
commands. Other facts do nothing on a click.

In Items search results, a folder icon leads the full, clickable folder path below the selected item's facts, even when
the search is limited to one folder. Click it or focus it and press Enter to browse that folder in Items with the
item still selected. A plain folder listing does not show the link.

The date is the created date where the active search matches it, else the modified date where the search matches
that, else the original date. It is the system's short date - ISO where the system has none - without the time or a
change of time zone, and links to a search for its day; an invalid date shows no row. On this day follows it, with
the number of years, the item's own among them, as [product design](product.md#selection-and-viewing) describes; in
Items it is a link.

The location links the place, the state and the country, each to a search at its own level. An item with a position
and no place shows Loading... until its place is found, then that place, linked at the place's or the country's
level. Show in Explore follows wherever the item has a position. Tags are bounded to six visible values plus a
remainder count. Each tag is a link to its search; so is each person, six at most, with a count of the rest.

For one photo, video or sound, Fullscreen reserves 30% for a padded description, 40% for controls and facts and 30% for
a centered row of whole thumbnails. Only the panel backgrounds are translucent. Drag the rail above the row to
resize the thumbnails. The audio or video playback row spans the center
above the heading. Zoom presets for photos, Slideshow and Fullscreen (exit) sit beside the heading.
Tag, star ratings, photo rotation and Edit follow on the same line where applicable, wrapping in groups as needed.
Compact facts use the same inline styling as in Items: the date, On this day, dimensions, music and retro game details
where present, people and Location. File tools stay in Items.

For one item the description panel follows. Its title row holds the title, the link button, hidden where there are
no links, Copy, and an edit button, which opens the metadata editor with the keyboard in Description
([product design](product.md#metadata-editing-and-files)). Its fields are the description, the synopsis and the
comment, then the Windows title, Windows subject and Windows comment where Explorer shows text of its own
([Metadata](metadata.md#windows-own-tags)). One field is shown open, its name the title. Several are titled
Description, each a toggle summarised as its name and text on one line, or its name and Duplicate where the text
repeats; the first opens for a new item, and the fields left open stay open while the item is the same. Copy takes
every field, named where there are several and a blank line apart, repeats included. The link button lists the
addresses in every field, closed ones included. Fullscreen shows the first field's text alone.

## Text to Read

In Items the description's texts and the Metadata panel's detail text are text to read. A press on one gives it the
keyboard and the caret; a drag selects, Shift extends the selection, and a double-click selects the whole text.
While it has the keyboard, Ctrl+C copies what is selected and Ctrl+A selects all of it; the menus' Select All, Copy
and Cut keep their item targets ([product design](product.md#selection-and-viewing)). Over the text the pointer is a
text cursor, and over a link a link cursor.

Web and mail addresses in the description - http, https and mailto - are links, underlined under the pointer. A
press and release on the same address opens it; a drag that starts on one selects nothing. An agent sees each as a
link that opens only with the launch tier ([MCP](mcp.md)).

## Grading Controls

Right-click the selection title to copy it. A link in the title also offers Open link and Copy link address.
The creation date's tooltip includes the collection's count for that day when available.

One item's grading leads its actions in Items. Rate or Label opens its menu: one to five stars, Remove rating and
Reject, then the labels Select, Second, Approved, Review and To Do, and No Label. Its icon is a cancel mark for a
rejected item and a tag otherwise. Reject warns when every selected file has stars; a different label warns when
all selected files share one label. For a file Diffractor can edit, five star buttons follow, solid up to the rating.
The comparison shows each file's rating and label as facts; select one file to grade it. Fullscreen shows no
grading.

## Verbose Metadata Blocks

For one item with streams or blocks to show, Show verbose metadata - Hide verbose metadata once shown - sits below
the panels, and the choice is saved. The Metadata panel scrolls below the primary block and takes nothing from the
media's share. It is titled Metadata, with Copy. The tree shows each value to the right of its name.
Open the row with its chevron or Right to wrap long text, see the embedded image or read bytes in hex.
Left collapses it. The detail stays beside its name as the pane scrolls.

The streams come first, open: each as #N, its type and its title - an audio stream's name, else its language - over
its codec, with a video's profile, its FourCC where that is four characters long, its format and its own metadata. A
video's format names its pixel format, bit depth, colour matrix - marked assumed where the stream states none - full
range where it is, HDR transfer, and interlacing with the field shown first; a sound's names its sample rate,
channels and sample type; and a turned stream's adds its rotation.

Each block - EXIF, IPTC, XMP, RAW, ICC, Structure, Media, or Metadata for any other - is an open row with its size
where it has bytes, its count of values, and "not understood" where it did not parse; it shows where it has values
or raw data, or did not parse. Values open where their block says, and XMP's top-level containers open. XMP carried
in an EXIF XMLPacket opens as property groups; a packet with no properties stays bytes, as Raw data. Numeric values
expand into rows of numbers. Copy takes every row, indented by depth, including the full text of collapsed values.

The ICC profile's summary ends with how its colours are shown: mapped to sRGB, as sRGB, without the profile where
it cannot be applied, or by an HDR picture's own description ([Rendering](rendering.md#colour-profiles)). A still's
Structure block, as libfiles lists it, names its coded colour and its content light level where the format records
them, and a HEIF's, AVIF's or JPEG's gain map.

## Other Singular Files

Another file's panel is headed by its file name, with Pin beside it, and Rate or Label, Open and Tools under it. Its
facts are the folder, where the view does not show it; a retro game's title and system, as links, and up to eight
links to what the file holds, then a count of the rest; and the size, the original date and the modified date.
These dates, and the comparison's, are YYYY-MM-DD with the time unless it is midnight. Fullscreen lists the same
facts.

In Items a Commodore 64 disk's, tape's or program file's listing stands above the panel, where media does, and a
cartridge is drawn there as one, its title on its label, with Start under it. An archive that holds one shows it too
([product design](product.md#selection-and-viewing)).

## Comparison

The table has a title column, then A and B. Its rows are the name, the rating and label, the folder, the size, the
original and modified dates, the pixels and the duration; then the video and audio codecs, pixel format, place,
state, country, description, comment and synopsis; the sample rate, channels and sample type; and the camera, album,
artist, retro game, copyright and tags, each group's values joined with " / ". The folder row, the full path,
appears only when one of the files is away from the folders the view shows, and never in Fullscreen. A row empty on
both sides is left out. A value the same in both shows `=` in B, so what differs stands out; the name, size, dates,
pixels and duration always show both. The descriptive fields stay separate, a row each.

Above the table stand Pin A and Pin B, which pin or unpin that file; Unselect A and Unselect B, which unpin it where
it is pinned and unselect it; and Delete A and Delete B, which delete it as Delete does. Then comes whether the two
are the same: Files are identical where their sizes and checksums match, else Pixels are identical but files are
different, or Files are different, once the pixels have been compared.

Items shows two pictures or two videos side by side above the panel. Fullscreen shows them in picture mode, without
the panel; two sounds it shows as the stack with the panel, each fact as A | B, with - for a side that has none.

## Selection Summary

The summary names the folders - folder:NAME, or N folders - and the files - one file's group and name, or N items;
the folders the items are in that the view does not show, three at most as links, then a count of the rest; Rotate
anticlockwise, Rotate clockwise, Edit, Tag, Open and Tools; and the pinned item's name, led by the pin.

Three or more files and no folder show a collage above the panel: as many cells as the area holds at 96 by 96 or
more each, from 6 to 24, each picture cut to fill its cell. The pinned item leads, with the pin's badge on its cell.
The last cell counts what does not fit, as +N, or names the selection, as N items, while no picture is shown. A
file with no picture to show joins the remainder rather than leaving a blank cell. A selection of files and folders
gets no collage.

The summary describes the selected set; it is not a degraded comparison and does not infer common metadata that the
model has not computed.

## Presentation

Items and Fullscreen present a selection as a stack of panels: what the selection is shown as, the selection panel,
and the description.

| Selection | Items, above the panel | Fullscreen |
| --- | --- | --- |
| Photo, video | The picture | Picture mode |
| Two pictures or two videos | The two side by side | Picture mode, without the panel |
| Two sounds | - | The stack: the panel, A beside B |
| Three or more files, no folder | The collage | The stack: the collage |
| SID tune | The SID monitor | The SID monitor with playback overlay |
| Tracker module | The tracker monitor | The tracker monitor with playback overlay |
| Other audio | The visualizer | The visualizer with playback overlay |
| Cartridge | The cartridge, with Start | The stack: the cartridge |
| Disk, tape, program file | Select a runnable row, then Start | The directory and Start |
| Archive | Entry paths, sizes and dates; Compressed shows verified ZIP sizes and stays blank when unknown | The same table |
| Document, other file | Text, Markdown, CSV or hex | The same reader |
| A selection with a folder, two files that do not compare | - | The stack: Diffractor's mark |

In Items an audio or video file that cannot be opened shows nothing above the panel, and zoom mode shows only the
zoom viewer. Items centres the primary block while it fits, and scrolls from the top when it overflows. Media keeps
at least half of the pane where possible, so metadata cannot reduce it to a strip.

The reader scrolls independently. **Text** shows source, **Hex** shows the original bytes and **Wrap** changes
line wrapping. **Preview** renders Markdown or a CSV table. CSV with multiline fields, more than 16 columns,
more than 4096 lines or lines longer than 16 KiB opens as source. The header indicates a partial read.

One photo, video or audio monitor fills the client behind the three overlay areas described above.
The overlay hides in zoom mode and for a comparison. The stack is centred between the arrows, no wider than 1120, its panels 8
apart: what the selection is shown as, but for an archive or a comparison, then the panel, then the description,
hidden when empty. Two videos compared use a separate bottom transport.

For audio below 720 DIP, the playback row moves to a separate strip below the overlay.
Below 600 DIP the playback row and Details share the full strip without arrows. Below 320 DIP the clocks hide
to keep seeking available. Details replaces the monitor
with the selection information.

A monitor fits the space the stack gives it. The SID monitor is drawn smaller, down to three quarters, then gives
up its register grid, filter and output in turn, and then goes compact; the tracker's pattern shows the rows that
fit, up to 33 at native scale; the visualizer centres its [band of bars](rendering.md#presentation) with margins. Each part is a panel
in libdesktop's common background and inset, one gap from the next.

## Where this lives

- [model.h](../src/model.h) and [model_selection.c](../src/model_selection.c): the forms' rows -
  `df_view_state_create_selection_controls`, `df_view_state_populate_single_media_controls`,
  `df_view_state_populate_single_file_controls`, `df_view_state_populate_comparison_controls` and
  `df_view_state_populate_multi_selection_controls` - and `df_view_state_create_selection_description`.
- [view_items.h](../src/view_items.h) and [view_items.c](../src/view_items.c): `df_classify_media_presentation`
  and `df_view_items_paint_collage`; the panel, the description and the Metadata panel in
  `sync_selection_properties`, `sync_description`, `sync_verbose_rows` and `copy_verbose_metadata`; what stands
  above the panel in `sync_media_pane` and `sync_viewer_state`.
- [view_media.h](../src/view_media.h) and [view_media.c](../src/view_media.c): Fullscreen's picture mode and stack -
  `sync_media_view`, `paint_monitor_canvas`, `DF_MEDIA_STACK_MAX_WIDTH` and `DF_STACK_DESCRIPTION_MAX_HEIGHT`.
- [model_property.h](../src/model_property.h): `df_descriptive_fields`, `df_windows_differences` and
  `df_format_date`.
- [model_display.h](../src/model_display.h): the display a selection is shown as, and `DF_DISPLAY_MAX_SURFACES`.
- [files.h](../src/files.h): `df_file_type_is_media` and `df_can_compare_file_types`.
- [av_format.h](../src/av_format.h): `df_av_colour_text` and `df_av_scan_text`; [app_text.h](../src/app_text.h):
  `df_format_audio_stream_name`; [metadata.c](../src/metadata.c): XMP in an EXIF XMLPacket.
- The monitors: [ui_sid.h](../src/ui_sid.h) `df_sid_fit_monitor`, [ui_tracker.h](../src/ui_tracker.h)
  `df_tracker_fit_grid`, [ui_music.h](../src/ui_music.h) `df_music_visualizer_band` and
  `df_monitor_draw_panel`, and [ui_c64.h](../src/ui_c64.h) `df_c64_disk_paint`, `df_c64_cartridge_paint` and
  `df_c64_cartridge_title`.
- [ui_elements.h](../src/ui_elements.h): `df_layout_collage`.
- libdesktop's [ui.md](../../libdesktop/docs/ui.md); its [plain.c](../../libdesktop/src/ui/controls/plain.c)
  (`label_input`): text to read; [list.c](../../libdesktop/src/ui/controls/list.c): the inline properties; and
  [layout.c](../../libdesktop/src/ui/core/layout.c): how `UI_SCROLL_FIT` gives the media its share.
