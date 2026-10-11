# Metadata

This document maps Diffractor's properties to the metadata standards files keep them in, and says what Diffractor does
with them. [Product](product.md) owns what metadata commands mean; [File I/O](file-io.md) owns staging, sidecars,
backups and failure. libfiles reads and writes the blocks, packets and container tags, and its
[design](../../libfiles/docs/design.md) gives each format's fields: What each format is read and written as, Properties,
What each writable format keeps outside its packet, and How it writes.

Media files remain authoritative. The index stores derived property snapshots for search and display.

## Containers

| Container | Read | Write |
| --- | --- | --- |
| JPEG, TIFF, PSD | EXIF, IPTC, XMP | XMP, and the EXIF and IPTC fields an edit sets |
| PNG, GIF | XMP, and a PNG's EXIF | XMP |
| WebP | EXIF and XMP where present | XMP, and the EXIF it holds |
| HEIC, AVIF | EXIF and XMP | XMP and the EXIF it holds; a turn in its image's rotation and mirror |
| JPEG XL | EXIF and XMP boxes, Brotli-compressed or not | XMP and the EXIF it holds; a turn in its codestream's orientation |
| Camera raw | EXIF, and embedded or sidecar XMP | Sidecar XMP |
| DNG | EXIF and XMP, or its sidecar's XMP when it has one | Its sidecar when it has one, otherwise the DNG |
| JPX, WBMP, and MPEG streams (MPG, VOB, MP2 and kin) | Sidecar XMP | Sidecar XMP |
| MP4, MOV, M4A | QuickTime and iTunes tags, XMP | XMP; tags and rating in the Xtra box Windows reads, the created date in the movie header, copyright in `cprt` |
| MP3, MPA | ID3v2, XMP | XMP, and the ID3v2 text frames and POPM rating an edit sets |
| WAV, AVI | RIFF INFO, XMP | XMP, and the LIST INFO fields an edit sets |
| ASF, WMV, WMA | Windows Media attributes, XMP | XMP, and the Content Description, WM/Category, WM/SharedUserRating and File Properties fields an edit sets |
| FLV | `onMetaData`, XMP | XMP |
| MKV, WebM, FLAC, Ogg, AIFF | Their tags, and an AIFF's or FLAC's XMP | Not editable |

A converted or saved AVIF or JPEG XL is encoded with its EXIF and XMP ([File I/O](file-io.md#writing)). Read and write
are asymmetric on purpose: libfiles reads more container tags than the writers reconcile, so displaying a property does
not prove it can be stored back. A file type's traits - `DF_FILE_TRAIT_EDIT` and `DF_FILE_TRAIT_EMBEDDED_XMP`, flags of
`df_file_traits` in [files.h](../src/files.h) - gate commands before the write path runs.

## Property Mapping

| Diffractor property | XMP | Photo blocks | Audio and video tags |
| --- | --- | --- | --- |
| Title | `dc:title` | IPTC Object Name, EXIF XPTitle | ID3, RIFF, QuickTime, ASF and Matroska title |
| Description | `dc:description` | EXIF ImageDescription (else XPSubject), IPTC Caption | MP4 description, RIFF ISBJ, Matroska DESCRIPTION |
| Comment | `xmpDM:logComment`, read else from `exif:UserComment` | EXIF UserComment (else XPComment) | ID3, RIFF and QuickTime comment; ASF description |
| Synopsis | `xmpDM:synopsis` | - | MP4 `ldes`, Matroska SYNOPSIS |
| Tags | `dc:subject`, with `exif:XPKeywords` written beside it | IPTC Keywords, EXIF XPKeywords | MP4 and QuickTime keywords, RIFF IKEY, Matroska KEYWORDS, Windows' WM/Category |
| Rating | `xmp:Rating`, with `MicrosoftPhoto:Rating` written beside it | EXIF Rating and RatingPercent | ID3 POPM, WM/SharedUserRating, Matroska RATING |
| Label | `xmp:Label` | - | - |
| Artist | `xmpDM:artist` | EXIF Artist (else XPAuthor), IPTC By-lines | ID3, RIFF and QuickTime artist; ASF author |
| Creator | `dc:creator` | Written to EXIF Artist and IPTC By-lines | Written as ASF's author where no artist is set |
| Album, album artist, genre, track, disc, show, season, episode | `xmpDM:` of each | - | ID3, QuickTime and iTunes, RIFF and Matroska fields of each |
| Copyright | `dc:rights`, its URL `xmpRights:WebStatement` | EXIF Copyright, IPTC Copyright Notice | ID3, RIFF, ASF and ISO `cprt` copyright |
| Credit, source | `photoshop:Credit`, `photoshop:Source` | IPTC Credit, Source | - |
| Location text | `photoshop:City`, `State`, `Country` | IPTC City, Province/State, Country | - |
| Coordinate | `exif:GPSLatitude`, `GPSLongitude` | EXIF GPS, with altitude and speed | ISO 6709 location |
| People, and where their faces are | `mwg-rs` face regions, else Microsoft's regions; `Iptc4xmpExt:PersonInImage` | - | - |

A dash means XMP only. People and their face regions are [faces](faces.md)' to describe: which schema is read when and
how a region's area is turned upright ([§2](faces.md#2-people-the-files-name)), and how a name is written into a region
when a person is renamed ([§10](faces.md#10-saving-names-to-files)).

An item takes a still's EXIF and IPTC, then a recording's container tags, then its media properties, then a media
manager's `.nfo` ([below](#films-episodes-and-music)), then the packet, in that order (`df_file_scan_result_to_props`).
What a later source states replaces what earlier ones gave - and a packet states a property by holding it at all, even
empty - except that IPTC's keywords and by-lines join EXIF's; libfiles' design gives the rule in its Properties section.
So an empty `dc:subject` is an explicit empty tag list, while an absent one leaves legacy and container keywords in
place. Ratings are stars from 1 to 5, 0 for none and -1 for rejected, as `xmp:Rating` has them; Windows' percent scales
are converted, and a POPM rating is read from Windows Media Player's frame, else the first, on Windows Media Player's
scale. The QuickTime `rtng` atom is a content advisory, not a rating.

## Dates

Diffractor shows three dates, each answered by the highest-ranked source a file gives (`df_date_sources` in
[model_dates.c](../src/model_dates.c)):

| Date | Meaning | Sources, highest first |
| --- | --- | --- |
| Original | When the content was made | EXIF DateTimeOriginal, `exif:DateTimeOriginal`, IPTC Date Created, an ID3 original release date, a media manager's `.nfo`, a film's or episode's name, `photoshop:DateCreated`, the Windows shell's date taken for a cloud file not downloaded |
| Created | When this file or encoding was made | EXIF DateTimeDigitized, `exif:DateTimeDigitized`, IPTC Digital Creation Date, `xmp:CreateDate`, the container's creation time, a camera raw's own creation time, a rip date, the filesystem's creation time |
| Modified | When the file last changed | The filesystem's modification time, then EXIF DateTime, then `xmp:ModifyDate` |

The GPS time stamp is read beside them but answers none of the three. Where one date is shown, it is Original, else
Created, else Modified (`df_date_pack_best`).

A file's dates are kept in a date pack with the tags they were read from, sources that agree sharing one value, up to
four distinct values (`DF_DATE_PACK_MAX_GROUPS`); a further source is recorded but cannot answer. A value keeps its
form: a UTC instant - a container or filesystem stamp, converted when shown - or a wall-clock reading with or without an
offset. Readings of one wall-clock second merge, keeping a stated offset and the finer fraction, but a UTC instant and a
floating reading that display alike on this machine stay distinct. A date before 1800, after tomorrow, or on the first
day of the Unix or Mac epoch - a placeholder - is ignored (`df_date_is_valid`).

Conversion between UTC and local time - libdesktop's `sys_utc_to_local` and `sys_local_to_utc` - uses the zone's rules
at the timestamp's own date, daylight saving included, not today's offset, and keeps the fraction. A filesystem creation
time is a birth time: where a filesystem has none, the inode-change time is not substituted.

The index caches the date pack with a version, a group stride and a trailer length
([model_db_pack.c](../src/model_db_pack.c)), so a reader takes the fields it understands and skips longer groups and
trailers; a source bit's meaning is never reused. The compatibility fields `legacy_original` and `legacy_created` are
written beside the pack, and a row without a pack gives them as the legacy sources, ranked lowest and shown as "Indexed
before rescan". A date read from a file's name is never cached ([below](#films-episodes-and-music)), and the cache stays
disposable.

An edited Original is written to `photoshop:DateCreated` and `exif:DateTimeOriginal`, and an edited Created to
`xmp:CreateDate` and `exif:DateTimeDigitized` - both, so the file's own EXIF cannot outrank the edit - and to the
format's own date fields where it keeps them. A year set without a created date is written as `xmp:CreateDate`'s year.
An edit writes only the dates it sets, so a metadata save never writes a filesystem date as authored metadata.

## Photo Metadata

EXIF gives camera, lens, exposure, dimensions, orientation, resolution, colour space, GPS and capture dates; IPTC
editorial title, caption, creator, copyright, location text and keywords; XMP overrides or extends both and carries
Diffractor's edits. libfiles reads each block as its design's Metadata blocks section says: where a JPEG's IPTC is
found, the character set its text is read in, a TIFF's own directories, and which Orientation tag counts. The item, the
scan and every decoder read the orientation by that one rule, so a file is never shown turned one way and its thumbnail
another.

A pixel edit draws the orientation into the pixels it writes, and sets the EXIF's orientation upright and its dimensions
to the new picture's in every copy the block holds, changing nothing else in it (`df_metadata_exif_fix_dims`). libfiles'
lossless JPEG turn (`lf_jpeg_transformer_turn`) sets the same numbers where they stand, maker notes untouched.

An edit starts from the file's existing packet and writes only the fields it sets - into the packet and wherever else
the format keeps them ([Containers](#containers)) - so tags Diffractor does not display are never rewritten, and a
native field the edit does not set is left as it is. A photo's title, description and comment are given to libfiles for
Windows' XPTitle, XPSubject and XPComment as well, and a comment for a UserComment the EXIF already holds, as Explorer
and other programs read those before the packet ([Windows' own tags](#windows-own-tags)); libfiles' How it writes gives
each format's fields and where they go. A tag edit on a packet without `dc:subject` starts from the tags the item shows,
legacy keywords included. A coordinate taken out - as undoing a place written takes it out - goes from the packet and
from EXIF's GPS directory together, so the file's own cannot outlast it.

A conversion writes the source's packet - or, for a file libfiles cannot update, such as a camera raw without a sidecar,
the packet its scan finds - and fills what the packet lacks from what the item shows (`seed_from_shown`: title,
description, rights, creator, credit, source, city, state, country and tags), since the new format may have no place for
the source's IPTC. A source with no EXIF, IPTC or XMP is given a fresh EXIF block made from the item's properties
(`df_metadata_exif_make`), whose DateTimeOriginal is the Original date alone, never a Created or Modified date standing
in for it. A packet libfiles rejects whole, or one in which it cannot read or make what the edit touches, is never
written ([File I/O](file-io.md#failure-and-recovery)).

## Windows' Own Tags

Explorer shows a JPEG's or TIFF's Title, Subject and Comments from Windows' own EXIF tags before the packet: the title
from XPTitle, the subject from XPSubject, else ImageDescription, and the comments from XPComment, else UserComment.
Diffractor reads them by the same rule (`df_file_scan_result_to_info`), and its description is Explorer's subject. An
edit in Diffractor writes every copy, so the two agree after it. An edit in Explorer writes its own tags - a title to
the packet's title and description too, over what they held - so after one a comment or subject can differ from the
packet's.

Where Windows' title, subject or comment differs from the item's own (`df_windows_differences`), the item's description
section lists it after the item's fields as Windows title, Windows subject or Windows comment, until an edit writes them
alike again; ticking a field in Edit metadata writes it as it stands, so the item's own text can be written over
Windows' without retyping it. The item on show is scanned again whenever its file's modified time changes, by an edit
here or one in Explorer, so what the section lists is what the file holds. The EXIF block of the verbose metadata shows
each tag as stored.

## Audio And Video Metadata

libfiles' media scan reads every container libfiles knows - MP4 and QuickTime, Matroska and WebM, AVI, WAV, AIFF, ASF,
MPEG audio, FLAC, Ogg, FLV, MPEG-TS and MPEG-PS - without decoding: streams, duration, tags, XMP packet and cover art.
Its design's Audio and video section gives the model: FFmpeg's codec names and stream numbers, and tags filed under the
properties FFmpeg's demuxers file them under, so the Windows tags and ratings libfiles writes (MP4's Xtra box, ASF's
WM/Category and WM/SharedUserRating, MP3's POPM) read back from where they were written. A file libfiles cannot describe
whole has its streams described by FFmpeg, and its tags too when libfiles' scan did not succeed. MP4 and MOV writes
leave the iTunes atoms as they are, so software that reads neither the packet nor the Xtra box may still show an older
value.

The cover art is the front cover, else the first picture of the recording; an icon, or the picture ID3 and FLAC call "a
bright coloured fish" - the type a store embeds its drawing of the track's waveform under - is never taken for it, by
the scan or by the player. One comment is shown: an untagged one, else one in the UI language, else any; where FFmpeg
reads the tags every text field is chosen so, which reads a tag a Matroska file states only in another language than its
default (`TITLE-ger`). The info panel lists every tag under the name the container stores it by, beside the container's
structure.

A date keeps the zone the file states: a creation date with its offset, as Apple's cameras write it, is the time the
camera's clock showed, as a photo's EXIF time with its offset is; a UTC instant, as an MP4 movie header holds, is
converted for display; and a date alone, as an MP3's ID3 date often is, is that day wherever it is shown. A tag giving
only a year (`©day` 1998, `TYER`) dates its track or film to that year.

Duration, streams, codecs and their profiles, bitrate, frame rate, pixel format, audio sample type, bit depth and HDR
transfer are technical properties, never written through the metadata editor, and named in Diffractor's terms whichever
library read them: codecs by short name (`h264`, `mpeg2`, `dv`, `pcm`), a pixel format as chroma with any depth past 8
bits (`yuv420`, `yuv422 10bit`), and the sample type as the stream codes its samples - `16bit`, `24bit`, `float` for PCM
and lossless audio, none for a lossy codec.

A video's shape also comes from the container, not its frames: the sample aspect ratio gives the displayed dimensions of
anamorphic video, and the display matrix its orientation - its turn, and its mirror where the transform reflects the
picture, numbered as EXIF numbers an orientation - so a scan that never opens a frame describes the shape the player
shows.

## How A Picture Is Coded

How a picture or video is coded is read from the file alone, indexed for search, and never written: its colour profile -
its ICC profile's own name, else the primaries its coded colour description names (`sRGB`, or `BT.709` for video;
`BT.601`, `BT.2020`, `DCI-P3`, `Display P3`), and none for a file that states neither, rather than the sRGB it most
likely is; its bit depth; a video's frame rate; whether it is HDR - coded with PQ or HLG, or a photo carrying a gain map
(Ultra HDR, ISO 21496-1 or Apple's); and whether a picture is the first frame of an animation or has an alpha channel.
`color:`, `bits:`, `fps:` and `hdr:` (`hdr:hlg`, `hdr:pq`, `hdr:"gain map"`) search them; a whole frame rate finds what
rounds to it, so `fps:30` finds 29.97 too.

## Commodore 64 Images

A disk, tape, cartridge or program image is described by what the C64 lists of it: the name it gives itself as its
title - a disk's header, a tape's, a cartridge's - `Commodore 64` as its system, as a SID tune's is, and the names of
the files it holds, one a line, as its contents. Search reads every name, and `contents:` asks for an image holding a
file of one name; the vocabulary offers the first 64 names of each image. A G64 or a Lynx archive is described by the
disk it unpacks to, and a TAP by the first name its loader gives. An image inside an archive is not described.

## Films, Episodes And Music

A video's name says what most downloads are: a film's title and year (`Dune.2021.2160p.WEB-DL`), an episode's show,
season and number (`Show.S01E02`, `1x02`, `S01E01E02`, a special as `S03E00`, a dated episode as `Show.2024.01.07`), and
the release tags around them. These are read as the item loads and fill only what the video's own tags leave out; a
container title or comment that is only a release name, a website or the file's own name counts as absent. An episode
whose name leaves out its show takes it from its folders: `Show/Season 2/S02E05.mkv`. Values read from names are marked
(`from_name`) and never cached, so a better reading of names needs no rescan.

What a collection folder holds, chosen in [Options](product.md#options), decides what its videos are:

| Folder holds | A video is |
| --- | --- |
| Decided by each file's name (default) | An episode when its name numbers one; a film when its name carries a release tag and a year, or a media manager dates it |
| Films and TV shows | An episode when its name numbers one; otherwise a film |
| Personal recordings, Music | Never a film or an episode, whatever its name |

A film files under its release year and an episode under the day it aired, read from the name, when the file's own dates
name another year or day, so a download does not file under the day it was copied. Such a date shows as "File name"
among the item's dates.

An MP4 marked a film (`stik` 9) is never an episode, whatever its `tvsn` and `tves` say. Matroska tags that name their
level give a show, season and episode: `COLLECTION/TITLE`, `SEASON/PART_NUMBER` and `EPISODE/PART_NUMBER`.

With Options' .nfo setting on, the `.nfo` a media manager - Kodi, Jellyfin, Emby - keeps beside a video gives its title,
plot, genres, studio, year, show, season, episode and premiere or air date. That is the video's own `<name>.nfo`, else a
film folder's `movie.nfo` when the video is named for its folder, with the show from the `tvshow.nfo` in the episode's
folder or the one above. Its values are set over the container's tags and under the file's XMP, a date read from one
shows as "Media manager .nfo", and a film it dates is a film whatever its name. A release group's text `.nfo` is not XML
and reads as nothing. `.nfo` files, like subtitles, travel with their video as sidecars.

A track or film with no art of its own takes the art kept beside it. A video first takes its own `<name>-poster.jpg` or
`<name>-thumb.jpg` (or `.png`). An album takes its folder's `Folder.jpg`, `cover.jpg`, `front.jpg` or `AlbumArt.jpg`; a
film named for its folder, as media managers lay films out (`Dune (2021)/Dune (2021).mkv`), its folder's `poster.jpg`,
`folder.jpg`, `cover.jpg` or `movie.jpg`. Folder art is never given to a video not named for its folder: beside home
videos, many films, or a season's episodes, it would make every video look the same.

## Panorama

An image is a panorama only when GPano metadata declares it: libfiles maps `ProjectionType` to equirectangular,
cylindrical or an unspecified panorama, and other GPano fields declare an unspecified one when it is absent. Aspect
ratio alone never declares one. Full dimensions and crop offsets are read when the item is displayed
(`df_metadata_xmp_panorama`); a crop that leaves the full panorama, or whose size differs from the decoded picture's, is
replaced by one assumed from the picture - its width the full width, the full height at least half that, the picture
centred in it. A valid embedded declaration - read from HEIF, AVIF and JPEG XL too, compressed boxes included - wins;
otherwise a sidecar's is read on its own, never joined to an incomplete embedded one. These values feed
[zoom.md](zoom.md#panorama) and are never written back.

`@panorama`, or `@pano`, which canonicalizes to it, searches the declared projection; `@wide` asks the shape instead
([product](product.md#navigation-and-search)).

## Where this lives

- libfiles' [properties.h](../../libfiles/include/libfiles/properties.h): the one table each block is read by, marking
  what it states, and the one rule reconciling them.
- [files_update.c](../src/files_update.c)'s `df_file_scan_result_to_props` and `df_apply_properties`: what an item takes
  from a still's EXIF and IPTC, a recording's tags, a media manager's `.nfo` and the packet, in that order;
  `df_apply_properties` is the one place libfiles' properties meet an item. Its `df_file_scan_result_to_info` reads what
  the info panel shows, Windows' own texts among it.
- [metadata.c](../src/metadata.c): writing and listing. `df_metadata_edits_apply` maps an edit into the packet and
  `legacy_edits_of` into the fields outside it; `df_metadata_xmp_*` reads and writes packets and sidecars;
  `df_metadata_exif_*` writes EXIF through libfiles - a fresh block with `lf_make_exif`, an upright picture's numbers
  with `lf_set_exif_numbers` - and lists it with `lf_list_exif`; `df_metadata_iptc_*` lists IPTC with `lf_list_iptc`.
- [model_dates.h](../src/model_dates.h) and [model_dates.c](../src/model_dates.c): date sources, their ranking, and the
  date pack.
- libdesktop's [time.h](../../libdesktop/include/libdesktop/sys/time.h), with
  [time_win.c](../../libdesktop/src/sys/win/time_win.c) and [time_posix.c](../../libdesktop/src/sys/posix/time_posix.c):
  conversion between UTC and local wall time by the rules of a timestamp's own date.
- [files_update.c](../src/files_update.c)'s `df_scan_media_file` and `parse_media_properties_into`: an audio or video
  file as libfiles' media scan reads it, in Diffractor's own terms; and its `parse_metadata_ffmpeg_kv`, the tags
  [av_format.c](../src/av_format.c)'s `df_av_format_decoder_extract_metadata` reads through FFmpeg for a file libfiles
  cannot describe whole.
- [model_property.c](../src/model_property.c): shared property identity and formatting; `df_item_metadata_read_colour`,
  a picture's colour profile and HDR from its profile name and coded colour description; and `df_windows_differences`,
  Windows' own texts that differ from the item's.
- [files_update.c](../src/files_update.c)'s `df_files_scan_c64_media`: a Commodore image's listing as its properties.
- [files.c](../src/files.c)'s `df_scan_info_from_path` and `df_derive_name_values`: films, episodes and shows read from
  file and folder names, and what a video is; [model_index_scan.c](../src/model_index_scan.c)'s
  `df_index_state_library_kind_of`: what each collection folder holds.
- [files_update.c](../src/files_update.c)'s `df_read_video_nfo` and `df_apply_nfo`: media managers' `.nfo` files;
  [files.c](../src/files.c)'s `load_folder_art`: the art kept beside music and films.
- [model_db_pack.h](../src/model_db_pack.h), [model_db_pack.c](../src/model_db_pack.c) and
  [model_db.c](../src/model_db.c): cached metadata serialization.
- [files.c](../src/files.c), [files_update.c](../src/files_update.c), [files_heif.c](../src/files_heif.c),
  [files_jxl.c](../src/files_jxl.c) and [files_raw.c](../src/files_raw.c): format dispatch and scan publication. Every
  still - JPEG, PNG, WebP, GIF, TIFF, PSD, BMP, HEIF and AVIF, and JPEG XL - is scanned by libfiles, whose result
  `df_scan_still_libfiles` maps onto a `df_file_scan_result`; [files_heif.c](../src/files_heif.c) decodes the HEIF
  thumbnail item a scan wants, and libfiles reads a JPEG XL's compressed boxes with its own Brotli decoder.
