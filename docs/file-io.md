# File I/O

This document owns the path from media bytes to displayed pixels, media and sidecar writes, coherent read-back, and
failure outcomes. [Metadata](metadata.md) owns property-to-tag mappings; [Rendering](rendering.md) owns image budgets
and presentation; [Zoom](zoom.md) owns scale and centre; and [Product](product.md) owns user-facing operation semantics.
libfiles owns the codecs, the metadata parsers and the metadata writers
([libfiles' design](../../libfiles/docs/design.md)); this document describes what Diffractor does with them.

## Contract

- Loading, decoding, and the writes of an edit, a conversion or a metadata update run on worker queues, off the UI
  thread and outside index locks.
- Display uses the best available representation at once and replaces it only with a better one.
- Metadata-only changes avoid pixel and thumbnail reloads when presentation is unchanged.
- A failed metadata scan leaves the previous properties and scan time alone. A usable thumbnail for the same file
  revision can still be cached and displayed. TIFF decoding tries FFmpeg first, then the first page from libfiles.
- A staged write leaves the live destination untouched until replacement, and makes a requested backup before
  replacement begins.
- A caller that reviewed a free destination can make staged publication fail if the destination appears before the final
  move; one that reviewed a replacement can require the destination still to match that review, by modified time and
  size, just before the swap (`df_file_update_publish`).
- An in-place metadata write trades full rollback for bounded cost: failure is reported and the file rescanned, without
  the staged path's prior-byte guarantee.
- A successful write publishes the bytes and modified time actually written, including on SMB.

## Reading: The Display Phase Ladder

The selected item's display is a `df_texture_state`. It starts from the item's thumbnail when the item has one, and
works up through the representations that apply without blocking input:

| Phase | What shows | For |
| --- | --- | --- |
| 0 | Nothing: the viewer's ground | An item with no thumbnail yet |
| 1 | The item's thumbnail | Every item that has one |
| 2 | The embedded preview | A RAW file |
| 3 | The image, decoded for the display | Any other image |
| 4 | The RAW file developed | A RAW file, when Always show RAW photos is chosen |

Phases that do not apply are skipped. The first load runs on `DF_QUEUE_LOAD` and asks for a RAW file's preview; when it
gets one and the `raw_preview` setting is off - Always show RAW photos (slower) rather than Show RAW preview if
available (faster), the default - the RAW file is developed on `DF_QUEUE_LOAD_RAW`, which keeps only the latest request.
A result is published only while its load generation is current, so stale work cannot replace a newer item or a better
phase.

Decode requests use the display's size where the codec supports scaled decode; what stays decoded, and texture upload,
are [Rendering](rendering.md#image-budgets)'s. The thumbnail that stands in first is decoded on `DF_QUEUE_RENDER`, a
loaded image on `DF_QUEUE_RENDER_DISPLAY`. A picture file over 256 MiB, other than a RAW file, is not read into memory:
a thumbnail scan of one still reads its header and metadata but makes no thumbnail, and loading it for display fails as
too large.

When a still offers several embedded thumbnails, a successfully loaded later candidate replaces the earlier one of
the same representation and releases it. An unreadable candidate leaves the earlier thumbnail in place.

Archive listings (`df_files_list_archive`) keep reading after a header warning, skip an entry whose name cannot be read,
and stop after 100,000 headers. An entry's time is its modified time, else its change time, converted from Unix time
into the application's UTC units. ZIP export declares UTF-8 names and keeps classic headers, switching an entry to ZIP64
only when its size or offset does not fit 32 bits (`df_zip_entry_needs_zip64`).

### When An Image Cannot Be Shown

Header dimensions and the estimated decoded bytes are checked against the decode budget before a large allocation, and
an image over it shows `DF_DISPLAY_PROBLEM_TOO_LARGE`. A load that fails as too large (`DF_LOAD_FAILURE_TOO_LARGE`)
shows that at once; any other failed load is tried up to three times, then shows `DF_DISPLAY_PROBLEM_FAILED` - except a
failed RAW development, which leaves the preview showing. A load that ends in failure drops its textures rather than
keep a thumbnail that could be mistaken for the full image, and takes the source's dimensions where the load read them.
A decode error fails its item alone; the worker goes on to the next.

## Writing

`df_files_update`, and `df_files_update_av` for Edit's lossless video and sound edits, run on `DF_QUEUE_WORK` and share
one path, `df_files_update_impl`:

```text
no effective change                      -> return without touching disk
metadata-only change that fits the file  -> patch the destination in place
metadata-only format using a sidecar     -> stage and replace the sidecar
all other changes                        -> stage, edit, back up if requested, replace, rescan
```

The stage is created in the destination folder, as a new file with a unique name (libdesktop's `sys_temp_file_beside`).
A metadata edit starts from the source's packet, keeping what the edit does not mention. For a format libfiles writes, a
staged metadata-only edit - one that does not fit the file, a Save As, or one with a backup - is planned against the
source before anything is staged (`df_metadata_xmp_stage_update`): one that fits the space the file holds patches a
copy, which the file system may make without moving the bytes, and any other is written to the stage in one pass over
the source rather than copied and rewritten. Other formats are copied, then updated (`df_metadata_xmp_update`). When a
sidecar must change too, a rollback copy protects the media and sidecar pair across the two replacements. Temporary
paths are removed on every failure path.

Edit checks the source's attributes and a full-file CRC-32 on opening and again before publishing the staged result.
The worker reads sequentially in 1 MiB blocks using zlib-ng's accelerated checksum. A change can leave both size and
timestamps intact, so even on a network share Edit reads every byte. Cancelling stops the check between reads.

A requested backup, `<name>.original<ext>`, is copied before replacement and never overwrites an existing one. Only Edit
asks for one: when the `create_originals` setting is on, as it is by default, and, for a photo, only when the save
changes its pixels. Every other write asks for none.

### JPEG XL, HEIC And AVIF

libfiles updates the metadata of a JPEG XL, a HEIC and an AVIF in the file's own boxes or items, compressed boxes
included, as the "How it writes" section of [libfiles' design](../../libfiles/docs/design.md) describes. Rotate writes a
quarter turn as the file's own orientation - a JPEG XL's codestream header, a HEIF's image rotation and mirror and its
thumbnail's - with the EXIF made to agree, rather than encoding the picture again; a JPEG XL whose header cannot take
the turn (`jxl_takes_orientation`) is turned as a picture instead. Diffractor encodes AVIF, through libfiles' libheif
and libaom, but not HEIC, whose encoder for libheif, x265, is GPL: any other edit encodes an AVIF's or a JPEG XL's
picture again, and saves a HEIC's as a copy of its own - a JPEG, or an AVIF where the HEIC holds more than eight bits,
HDR or a gain map (`df_edit_offers_avif`; [Product](product.md#metadata-editing-and-files)).

A pixel write producing a JPEG XL or an AVIF - an edit, Convert, Save As, a shared copy - encodes the packet an update
would write (the edit, and from another format what the source shows that its packet lacks) into the new file's own
boxes or items beside the source's EXIF, so no update follows. The file's own orientation holds the turn it ends with -
a HEIF reader applies it whatever the EXIF says - and the EXIF is made to agree. A HEIF is decoded turned by its item's
rotation and mirror, which the EXIF orientation a phone writes beside them describes again, so a copy made from one is
written upright with that orientation reset. A JPEG XL moved unchanged is copied as it is.

A JPEG written as a lossless JPEG XL, at its own size and turned by quarter turns at most, is repacked rather than
encoded from its pixels (`repack_as_jxl`): libjxl recompresses its coefficients, keeping the JPEG to give back byte for
byte, and the packet the JPEG XL is to hold - with what the JPEG shows from its IPTC - is written into the JPEG first,
so the JPEG given back holds it too. Such a JPEG XL gives its JPEG back to a write that starts from its picture: saved
as a JPEG at its own size it is that JPEG, whatever quality a conversion names; saved as a JPEG XL it stays repacked,
unless a conversion asks for its settings or a lossless JPEG XL is asked for. Rotate turns it by its codestream's
orientation where its JPEG's EXIF holds an orientation to turn with it. Otherwise a turn, or any other edit, is made to
the JPEG as to a JPEG of its own - losslessly where a turn's blocks allow, else encoded again against its own tables and
segments - and the result repacked. libjxl cannot keep a CMYK, arithmetic-coded or 12-bit JPEG, which is encoded from
its pixels.

### Pixel Writes

A pixel write in the file's own format keeps how the file was compressed: a JPEG is encoded against its own quantization
tables; a WebP stays lossless if it was, or is written at no less than the quality libwebp estimates it had; a JPEG XL
stays lossless if it was, as does an AVIF coded as RGB itself, as a lossless one is. Convert asks for its settings, so
what it writes follows them. An animation - a WebP, a PNG or a JPEG XL with frames, or a HEIF image sequence - shows one
still: its first frame, or the image a PNG or a HEIF keeps for a viewer that does not animate. Its picture is never
written back over it, which would keep that still alone: turning or editing one in place fails and leaves the file as it
was, while a copy made by Convert or Save As is made of that still.

A pixel edit loads its source with `DF_DECODE_INTENT_EDIT` - at sixteen bits a channel where the file holds more than
eight: a 16-bit PNG, a HEIF or AVIF of ten or twelve bits, a JPEG XL of more than eight, or a developed raw file - and
works at that precision: PNG and JPEG XL are saved at sixteen bits, AVIF at ten, or twelve for a twelve-bit source, and
JPEG and WebP are rounded to a byte once, as they are encoded. Where the decode budget holds only a byte a channel the
edit is made at that, and the Edit panel says so.

An HDR picture - PQ or HLG - is loaded as its signal, with the description libfiles reads of its colour and light
(`df_picture_signal`), which the AVIF, JPEG XL or PNG it is saved as writes back. Its geometry is edited as the signal
is, and its colour as the SDR rendition the Edit view shows: libfiles' `lf_carry_sdr_edit` scales the signal's light by
what the adjustment did to the rendition. Saved as a JPEG it is that rendition with a gain map made for it; as a WebP,
the rendition alone. One too large to edit in HDR is edited as its rendition, which never replaces it: Edit saves a
change to its pixels as a copy, and a Rotate that would have to re-encode it fails and leaves the file as it was - a
quarter turn of a HEIF or a JPEG XL, written as an orientation, still saves over it.

A picture whose ICC profile describes colours other than sRGB's - a phone's Display P3, a camera's Adobe RGB (1998) - is
loaded in those colours for an edit, which keeps the profile (`df_picture_signal`'s `profile`), and its colour is edited
as the sRGB rendition the Edit view shows: libfiles' `lf_carry_srgb_edit` carries what the adjustment did to the
rendition back into the profile's colours, a pixel it left coming back exactly as it was, and the profile is written
with them, so a colour outside sRGB keeps what of its gamut the edit does not take.

A gain map - Ultra HDR's, Adobe's, Apple's or ISO 21496-1's, in a JPEG, HEIF or AVIF - says how much brighter each part
of the photo is shown on an HDR display, and goes with the photo (`edit_gain_map`, `with_gain_map`): turned,
straightened, corrected for perspective, cropped and scaled as the photo is, at its own resolution - in a JPEG
losslessly, with a lossless turn, where its blocks allow - and keeping its own values, which scale whatever colour the
edit gave the photo. A JPEG's is attached after the new photo with the multi-picture index and XMP signalling its
metadata calls for; an AVIF's is written as an ISO 21496-1 tone map, so a HEIC copied as an AVIF or a JPEG keeps it.
PNG, JPEG XL and WebP hold none and leave it out. A gain map that cannot be edited is left behind, and the photo then
says none follows; the metadata update after a re-encode keeps the index and the XMP's account of the gain map true to
the file. A copy in a format that cannot hold the photo's HDR or its gain map says so before it is written
(`df_edit_save_loss`), and Convert's formats say what each keeps.

### Paste, Drop And Copy

These move files, not pictures. Copy and Cut put the selected items' paths on the clipboard (`cut_copy_invoke`). Paste
(`edit_paste_invoke`) takes only files from the clipboard: it copies them, or moves them after a Cut, into the first
folder shown, else the home folder, replacing a file of the same name there; records the change; and opens what it made.
It copies on the UI thread. Files dropped on the window from outside open the first of them (`handle_window_drop`), or,
in the movie view, are added to the movie. Items dragged within Diffractor onto a folder item are moved there, or copied
with Ctrl, as a queued file operation (`items_folder_drop`).

Copy To and Move To refuse to put a folder into itself or one of its descendants, even when the destination is an alias.

### Lossless Video And Sound Edits

`df_files_update_av` stages Edit's video and sound edits as an update does: `df_av_remux` copies the source's packets
into the stage with FFmpeg's muxer for the destination's format - the file's own, or MP4 - trimmed, without the sound,
or turned by the track's matrix, re-encoding nothing; an MP4 made from another format starts where the source's timeline
does. FFmpeg writes back only the tags its demuxer read, so the stage is then given the source's XMP packet and the
rating and tags the item shows, where the copy's format keeps a packet; a format whose metadata is in a sidecar keeps
that sidecar, and Save As writes one beside a copy that cannot keep a packet. An MP4-family copy asked for its index
first, or whose source had it there, is rewritten last by `df_av_move_index_first`, its movie box moved before its media
and every chunk offset with it - last, because a metadata update writes a movie box that has to grow whole at the end of
the file. The stage replaces the destination, behind a backup if requested, and is rescanned through its handle, from
which the player reopens.

A source that cannot be read to its end fails the copy rather than saving the part before it - unless the copy is
repairing: then it reads on past what cannot be read, leaves out packets the muxer refuses, reports what it left out,
and replaces its own source only after making a fresh backup. If the backup name is taken, the repair
requires Save As. A save can be cancelled until the stage would replace the destination,
so one cancelled while its tags are written still stops. A cancelled or failed copy removes the stage and leaves the
destination as it was.

## In-Place Metadata

In-place writing is allowed only with no path or pixel change and no backup request, for every format libfiles writes,
which carries the `DF_FILE_TRAIT_IN_PLACE_METADATA` trait: JPEG, PNG, GIF, WebP, TIFF and DNG - one with no sidecar -
JPEG XL, HEIC and AVIF, PSD, the MP4 and ASF families, WAV, AVI, MP3, MPA and FLV. `df_metadata_xmp_patch` has libfiles
plan the edit against the live file through one handle no one else may open meanwhile. An edit that fits the space the
file holds - a packet that keeps its length, EXIF values of the same size, ID3 padding, the JUNK after a RIFF chunk, or
what is new appended at the end, as a TIFF's directories and an MP4's boxes are - is patched where the file lies:
nothing the file holds moves, the writes go in flushed steps ordered so that an interruption leaves a file that reads
whole with each field old or new, and a rewrite that keeps its length writes only the span it changes. The patched file
keeps its identity, named streams and attributes. An edit that does not fit is staged, as above.

An in-place write that fails without changing the file - as one that loses a sharing race does - waits for the file to
unlock (`wait_for_unlocked_write`, ten tries 25 ms apart) and is tried once more; one that changed the file's modified
time or size fails at once. With no complete prior copy, byte-for-byte rollback cannot be promised once the live file
has changed.

## Sidecars

A format without embedded XMP keeps its metadata in a sidecar: the one beside the file, as Adobe's `<name>.xmp` or
darktable's `<name>.<ext>.xmp`, else a new `<name>.xmp`. A DNG holds a packet of its own, but one with a sidecar beside
it - under either name - is read from that sidecar and so written there too, Camera Raw's rule for a DNG unless told to
ignore sidecars; a DNG without one is written itself, as Lightroom writes one, and only a sidecar known not to exist
sends an edit into the DNG (`df_metadata_xmp_sidecar_holds_metadata`). A metadata-only edit to a raw's sidecar changes
only the staged sidecar; the media bytes stay untouched. A raw's first sidecar starts from the effective source packet,
so embedded XMP is not shadowed by an otherwise default sidecar. An existing sidecar, even an explicitly empty one,
stays the higher-priority source; an unreadable one fails the edit rather than being replaced. For a combined media and
sidecar update, the media replacement completes first and is rolled back if the sidecar replacement fails.

Import treats automatic sidecars as companions, not extra rows. When collision resolution sends two primaries sharing
one sidecar to different basenames or folders, each destination gets the sidecar. A completed companion copy is reused
only by the same source and destination pair, and is revalidated first. Move keeps the source sidecar until every
dependent primary has moved; skipped, failed and cancelled sources keep their metadata.
If a primary fails, Import checks the companion's contents before rollback. A changed or unreadable copy
is left alone and Import reports where to find the retained backup or copy. If the primary moved but
the original companion could not be removed, the move is recorded and the remaining file is reported separately.

## Coherent Read-Back

Every successful write is rescanned so the index, thumbnail and displayed properties describe the new bytes. A staged
replacement (`replace_file_op`) keeps a handle to the staged file through its rename (libdesktop's `sys_path_replace`)
and rescans through that handle, so a stale by-name SMB cache cannot return the old destination after the swap. Where
the replacement fails with the handle open, the handle is closed and the file replaced by name; the result then carries
no handle, and the rescan reads by name.

Self-authored metadata-only changes publish the new metadata and modified time while keeping valid pixels; pixel or
presentation changes invalidate the display ladder (`df_texture_state_publish_written_image`). External changes are
discovered by folder comparison and treated conservatively, because their effect is unknown.

## Failure And Recovery

| Failure | Outcome |
| --- | --- |
| Stage or staged metadata cannot be produced | Live destination is unchanged; temporary files are removed |
| Requested backup cannot be created | Operation fails before replacement |
| Media replacement fails | Destination remains unchanged |
| Sidecar replacement fails | Media is restored from its rollback copy, or removed when it is new |
| In-place patch fails | One retry while the file is untouched, then a reported failure and rescan; no full rollback promise |
| A repairing video or sound copy is asked for without a backup | The copy fails: it leaves part of the file out, and no backup would keep it |
| The packet refuses the edit: libfiles rejected it whole as it read it, or cannot read or make a field the edit touches - a value where the packet holds an array, a region in a form its path cannot name | The edit fails with libfiles' reason, and nothing is written, the sidecar included |
| An item in a batch, read again just before its write, holds something other than what its run was reviewed against | Skipped and reported so, the batch going on; nothing is written to it |
| A batch item is read-only, or in a format Diffractor keeps no metadata in | The batch is refused before anything is written, saying which item and why |

Cancellation stops future items in a batch and reports completed, failed, skipped and cancelled items separately. It
does not claim to undo completed writes; a bulk change's Undo ([Product](product.md#undoing-a-bulk-change)) is a batch
write of its own.

Rename recovers a displaced, unfinished media file and all its sidecars as one group, under their original names if
available, else their reviewed names, else one collectively free numbered basename. Recovery never places a sidecar
beside an unrelated primary; a failed recovery reports the surviving paths.
File selection and single-item Rename refuse a companion list beyond the 16-name group limit instead of acting on a
partial group. Single-item Rename validates and prepares the companion paths before moving any file.

### Writing in bulk

A bulk change is one reviewed edit written across many items - a tag renamed or removed everywhere. Its batch write
(`df_view_state_run_bulk_change`) reads each item again just before writing it, from the file and its sidecar rather
than the index, which a change made outside Diffractor can leave behind, and writes it only while it still holds what
the review saw; its undo writes back only while the item still holds what the change wrote. The check compares the tags,
places, ratings and labels an edit sets, and takes an edit of anything else as changed since, so an item it cannot vouch
for is skipped rather than written over. The change keeps, for exactly the items it wrote, the edit that reverses each:
the item's own spelling of a removed tag, and a renamed tag's new name only where the item did not hold it already.

Before anything is written in bulk, the write gate in `tests/test_media_edit.c` holds: a tag renamed in bulk and undone
in a JPEG, a HEIC, a PNG, an MP4, a QuickTime movie, a WMV, an FLV, an MP3 and a raw file's XMP sidecar is read back
from each file, with nothing left beside it; a read-only file, and a format with no metadata Diffractor writes, are
refused before anything is written and left as they were; and one file is written again and again, each change read back
at once ([Testing](testing.md#taxonomy)). Run with `/test-temp:` on a network share, a mapped drive or a synced folder,
the same tests hold the write there.

## Where this lives

- [files.c](../src/files.c): `df_files_load`, the display and edit loads, and the decode budget.
- [files_update.c](../src/files_update.c): `df_files_update`, `df_files_update_av` and `df_files_update_impl` - staging,
  sidecars, backups and coherent handles (`replace_file_op`), and write result publication; `df_files_list_archive`; the
  JPEG XL repack; gain-map editing; and `s_still_formats`, the still image formats recognised by signature, one entry
  each for detection, header scanning, loading and decoding.
- [metadata.c](../src/metadata.c): `df_metadata_xmp_patch`, `df_metadata_xmp_stage_update` and
  `df_metadata_xmp_update` - the in-place patch, a staged metadata-only edit, and packet and sidecar updates.
- [media_edit.c](../src/media_edit.c): `df_apply_image_edits`, which edits an HDR picture's colour as its SDR rendition
  is shown edited, and a profile's colours as their sRGB rendition is.
- [view_edit.c](../src/view_edit.c): what Edit offers and says of a photo's depth and range, and its save.
- [av_format_convert.c](../src/av_format_convert.c): `df_av_remux`, the lossless copy of a video or a sound file,
  `df_av_plan_edits`, what that copy can do and leaves out, and `df_av_move_index_first`.
- [util_zip.c](../src/util_zip.c): ZIP creation, entry names, per-entry ZIP64 headers, and entry timestamps.
- [model.h](../src/model.h) and [model_selection.c](../src/model_selection.c): `df_texture_state`, the display phase
  ladder; [model_display.c](../src/model_display.c) and [model_display.h](../src/model_display.h): `df_display_state`.
- [model_index.c](../src/model_index.c) and [model_index_scan.c](../src/model_index_scan.c): change discovery, sidecar
  matching, scanning, and thumbnail scheduling.
- libdesktop's [path.h](../../libdesktop/include/libdesktop/sys/path.h): `sys_path_replace` and `sys_temp_file_beside`;
  its [transfer.h](../../libdesktop/include/libdesktop/sys/transfer.h): `sys_copy_file`.
- [app_commands.c](../src/app_commands.c): Copy, Cut and Paste; [app.c](../src/app.c) and
  [view_items.c](../src/view_items.c): drops.
- [view_rename.c](../src/view_rename.c): displaced rename groups and cancellation recovery.
- [app_util.c](../src/app_util.c): Import planning, shared companions, and their rollback; and
  [model_bulk_change.c](../src/model_bulk_change.c): `df_view_state_run_bulk_change`, `df_bulk_change_write` and the
  read/check before each write of a bulk change and of its undo.
