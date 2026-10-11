# Rendering

How Diffractor gets its pixels to the screen. libdesktop owns the backends, surfaces, textures, the draw list and
presentation ([draw.md](../../libdesktop/docs/draw.md), [drawing](../../libdesktop/docs/design.md#drawing)), and its
platform layer owns the graphics device, its loss and the GPU crash guard
([platform.md](../../libdesktop/docs/platform.md)). This document holds what is Diffractor's own: which renderer draws
each window, what stays decoded, how stills, video and audio reach the screen, the pictures Diffractor rasterises
itself, subtitles, video decode, HDR video and stills, colour profiles, and what follows a lost device or a failed
decode. Scale and centre are [zoom.md](zoom.md)'s; reading files is [file-io.md](file-io.md)'s.

## Backends

dd's [rendering rule](../../dd/docs/apps.md#rendering) has Diffractor choose its renderer: `df_app_config` asks
libdesktop for `PF_RENDER_AUTO`. libdesktop reads `-gpu` and `-cpu` only for an application whose default is
software, so Diffractor's executable takes neither, and its command line ignores them as it ignores every switch it
does not know.

libdesktop draws a window on the CPU when the window asks for software, while an agent session runs, and when the
window is neither the application's main window (`PF_WINDOW_APP`) nor one that asks for the GPU (`PF_WINDOW_GPU`).

| Window | Drawn by |
| --- | --- |
| The main window, on Windows | Direct3D 11 on a hardware device; the CPU rasteriser when none can be made |
| The other screen on Windows | Direct3D 11 when available, otherwise the CPU rasteriser |
| Menus, popups and dialogs | The CPU rasteriser |
| Every window of an agent session (`-mcp`, `-tool:`) | The CPU rasteriser |
| Every window on Linux | The CPU rasteriser, its frames presented through SDL_GPU |

Both renderers draw the same draw list, so a window looks the same whichever draws it. The visualiser's bars are
rounded rectangles in that list, and the globe, the sidebar's charts and the plasma are Diffractor's own rasters,
uploaded as textures ([Diffractor's own rasterisers](#diffractors-own-rasterisers)). One difference shows: the
toolbar's plasma keeps drifting once it has faded only while the main window is drawn on the GPU with animations on.

### What does not choose the renderer

- **`-no-gpu`**, which `.\dd.ps1 cpu` passes, turns hardware video decode off for the run. A restart keeps it, and a
  launch that carries it is never handed to a running instance.
- **Options' "Use hardware acceleration to draw the Diffractor user interface"** sets `use_gpu`, which, for all its
  label, gates hardware video decode alone.
- **Options' "Use hardware acceleration to decode video"** sets `use_d3d11va`. Both settings are on by default, and
  safe start turns both off ([crash-loop protection](design.md#crash-loop-protection)); what they gate is
  [Hardware video](#hardware-video)'s.

### YUV and P010 textures

`use_yuv`, on by default and without a control in Options, is read once at start (`df_connect_yuv_latch`). While it
holds (`df_yuv_textures_allowed`), a thumbnail may decode and upload as YUV planes - NV12 from a JPEG or a WebP - and a
video frame uploads as NV12, or at 10 bits as P010 (`df_render_p010_textures_enabled`, on). A still on show always
decodes to packed pixels.

## Image budgets

| Limit | Value | Named |
| --- | --- | --- |
| A file read whole to decode | 256 MiB | `DF_MAX_BLOB_SIZE` |
| A decode | 512 MiB of pixels | `df_render_max_decode_bytes` |
| A picture's texture | 256 MiB, and 16384 pixels a side | `DF_MAX_TEXTURE_BYTES`, `DF_MAX_TEXTURE_DIMENSION` |
| Pictures kept for going back | 5, holding 256 MiB decoded while not on show | `DF_MAX_RECENT_TEXTURES` |
| The gallery's thumbnails | 512 textures in 64 MiB | `DF_THUMB_CACHE_SLOTS`, `DF_THUMB_CACHE_BUDGET` |

**Before a decode.** A file over 256 MiB is not read; the load fails as too large and the log gives its size. The
decoded size is estimated as width x height x bytes a pixel, a JPEG's divided by the square of the factor it decodes
down by, and an estimate over the budget marks the picture too large and decodes nothing. Each codec checks its own
header against the budget too (`df_reject_over_budget_source`: FFmpeg's stills, TGA, BMP, HEIF and its gain map, JPEG
XL, PNG, WebP and PSD) and logs the format, its size, what it needs and the budget. FFmpeg's decoders, video's
included, refuse a picture of more pixels than the budget divided by what a pixel costs them: 10 bytes for Motion
JPEG and lossless JPEG, 4 for the rest (`df_av_codec_pixel_ceiling`).

**Editing.** A photo opened in Edit whose 16-bit or HDR decode would pass the budget is decoded at 8 bits and as SDR
(HEIF, JPEG XL, RAW and PNG), and the Edit panel says it is too large to edit in HDR, or at its full depth
(`df_edit_photo_note`).

**Fitting the texture.** A still is decoded at the size it is shown (`df_texture_state_calc_scale_hint`): the source
is divided by the largest whole factor, 2 or more, that still covers the larger of the view and the other screen
(`presentation_extent`), then held within the texture's limits - 64 Mi pixels, 16384 a side. A panorama asks for the
share of its full width its field of view needs. Sharper decodes for zoom are [zoom.md](zoom.md)'s.

**From thumbnail to picture.** A picture starts from its item's thumbnail: the encoded thumbnail stands in as what is
loaded, and the decoded thumbnail is staged as the first texture unless a texture, a staged surface or a problem is
already there (`df_texture_state_seed_placeholder`). When the file's load arrives, the still decodes on
`DF_QUEUE_RENDER_DISPLAY` (a stand-in's decode runs on `DF_QUEUE_RENDER`), holding the loading indicator meanwhile
(`df_loading_media_hold`). A new request cancels the last and moves `decode_generation` on, so a late result is
dropped. The UI thread uploads each decode in `df_texture_state_prepare_picture`, replacing the texture, and keeps the
larger of it and the decode it holds (`retained_surface`). A RAW shows its embedded preview first, and then, unless
the display options keep RAW files to their previews (`raw_preview`), reads the whole file on `DF_QUEUE_LOAD_RAW`,
which keeps only the newest read.

**Failure.** A load that fails is tried three times in all (`load_retry_count`). One that still fails, or a picture
that is too large, cancels its decode and lets go of the stand-in thumbnail and every surface and texture, so a
thumbnail never passes for the picture: the frame is left empty, keeping the source's dimensions where they are known,
and the log says why. An upload that fails keeps the texture already there. A RAW whose whole read fails keeps its
preview.

**Going back.** The display keeps the last 5 pictures shown, by path (`df_common_display_state_retain_texture`). A
kept picture not on show lets go of its decodes and textures (`df_texture_state_release_decoded_surfaces`) and keeps
what it loaded - a JPEG's, PNG's or WebP's encoded bytes, the decoded surface of any other format - so showing it again
rebuilds it without reading the file. While the kept pictures not on show hold more than 256 MiB decoded, the oldest
is let go whole (`df_retained_texture_eviction_indexes`). The gallery's thumbnail textures make room by dropping the
least recently used one that is out of view. A lost device lets go of the kept pictures, and of the shown pictures'
textures alone ([Resilience](#resilience)).

## Presentation

Stack views and dialogs in DIPs using `df_stack_gap`: 4 for a note under its label, 6 for compact controls,
8 for ordinary controls and form rows, 12 between groups and 16 between sections. The window scales the
layout once. Keep horizontal gaps and line spacing independent.

`df_classify_media_presentation` decides how the display shows what is selected:

| Selected | Shown as |
| --- | --- |
| Two items to compare | The two side by side, as pictures unless the first is audio to visualise |
| Several items | A collage, which fullscreen and the other screen show in the stack |
| A photo | The picture |
| A video | The picture, with its subtitles over it |
| A SID tune | The SID player (`src/ui_sid.c`) |
| A tracker module | The tracker (`src/ui_tracker.c`), with its bank below unless fullscreen |
| Other audio | The visualiser (`src/ui_music.c`) |
| An archive | A scrollable table of entry paths, sizes and modification dates, or the C64 file it holds |
| A running C64 program | The C64's screen, as a picture, with its controls |
| A C64 cartridge | The cartridge (`src/ui_c64.c`) |
| Other Commodore media | A scrollable blue directory with Start below the visible rows (`src/ui_c64.c`) |
| Anything else | The first MiB as text, Markdown, CSV or hex (`src/ui_document.c`) |

A tune or a video that cannot be opened is shown as its document. Text, hex, Markdown and tables fill the space
above the selection details. In Fullscreen the reader fills the view and Escape returns to Items. With nothing to show,
the canvas draws the application's logo at four times its size.

**Pictures.** A photo and a comparison are drawn by libdesktop's picture viewer (`UI_VIEWER`), which receives the
shown texture and, for a comparison, the second, side by side; whether a better decode is on its way; and smooth
sampling. Fit maps
to the viewer's fit, Fit width and Fill to its fill, and an explicit zoom passes its scale and centre
([zoom.md](zoom.md)). A panorama whose geometry is known and that is not flat is projected (`UI_PROJECT_PANORAMA`)
from its yaw, pitch, field of view and crop; its field of view steps through 13 stops from 120 to 9 degrees, starting
at 85 (`src/ui_panorama.c`). The other screen is given no panorama, so it shows one flat, at its own zoom.

**Video.** Each new frame replaces the video's texture, and the viewer draws it with an overlay, where the subtitles
are drawn ([Subtitles](#subtitles)). A still that replaces a video's frame lets go of the frame's texture.
Playback ticks update the picture, time and scrubber without rebuilding unchanged selection properties or layout.
While the user drags the scrubber, playback updates leave its position alone.

**Audio.** The visualiser (`df_music_visualizer_paint`) draws 32 bars a channel from levels of 0 to 1000 that
`src/av_visualizer.c` computes: an FFT of 1024 samples, binned by log frequency and smoothed. The Hann window,
bit reversal and FFT roots are computed once. Each stereo pair is a canvas part, so a change damages only
the bounds of changed pairs, including where the previous bars stood. The left channel's bars
rise and the right's fall. The player decodes ahead, but a window waits until playback reaches its centre
(10.7 ms from its start at 48 kHz). Repainting the same instant does not advance the bars. Levels stay nearly
linear near silence and compress louder peaks. Each pair shares a hue that varies with frequency and
combined level, and grows more opaque as the sound gets louder. The band sits centred with margins, growing
in whole multiples of 128 by 48 pixels up to 768 by 288, shrinking below 1x only for a smaller preview.
In Fullscreen the background follows the band with 8 DIP of padding on each side.
The rest line uses the text colour at 12% opacity.
A left click runs Play (`DF_CMD_PLAY`).

**The C64.** In Items and Fullscreen, the UI thread copies lib64's latest published BGRX8 picture into the view's own
buffer when notified. Libdesktop's `UI_PICTURE` (via `ui_bind_pixels`) uploads only a new picture and fits it without stretching,
above the centred Back and joystick buttons. Programs show the C64 listing without a second hex preview.
Replacing or leaving the screen unbinds the pixels and drops the view's texture. A disk's listing is a separate
texture, point-sampled at a whole scale and smoothed at any other.

## Diffractor's own rasterisers

Four pictures are drawn by Diffractor's code into CPU surfaces, which libdesktop then draws as textures, so they look
the same under either renderer.

**The globe** (`src/render_globe.c`) projects an equirectangular world map, with up to 16 mip levels, onto an
orthographic sphere in BGRA8. It works in bands of 16 rows, inverting the projection exactly every 16 pixels and
interpolating between, except beyond 80 degrees of latitude, where it inverts every pixel. It is lit in the view
plane, feathered at the limb and premultiplied. Explore's globe lays map tiles over it, to level 18 and nearest the
centre first, with stand-ins from a cache of 64 slots a band; it renders again when the view changes, and a change of
tiles alone waits 100 ms. The sidebar's globe draws without tiles and is point-sampled. Both callers pass no dispatch,
so the bands run on the UI thread.

**The sidebar's charts.** The pie (`pie_rasterize`) and the history chart (`history_rasterize`) draw into a
`df_chart_surface`: its pixels, a sample buffer at twice the size, and an id for each pixel that
`df_chart_surface_id_at` hit-tests. The pie draws again only when its size, its hole's colour, its data's
generation, its raised wedge or the hover over its centre changes; the focused wedge is lightened by 0.14 and raised,
and the hole takes the accent colour while the pointer is over it. The history chart draws at twice its size and
averages each 2 x 2 block down. A raised month keeps its resting hit area. After a pan or data refresh, the
calendar checks the pointer against the new hit map before updating the bubble. Both charts are point-sampled.

**The plasma** (`src/ui_plasma.c`) behind the toolbar's logo is a 96 x 96 BGRX8 field, made at most 20 times a second
(`DF_PLASMA_FPS`). It shows its colours while work runs or the pointer is over it, and otherwise fades over 8 s to
the sidebar's tone and moves at an eighth of its speed. The toolbar steps it while the window is not occluded and the
plasma is animated, busy, hovered or still active, and animates the faded plasma only while the window is drawn on
the GPU with animations on. `df_app_logo_paint` draws it smoothed. The logo's hover highlight fades in and out, and
changes at once with animations off (`df_app_logo_step_background`).

**The logo's information** (`src/app_info_bubble.c`) opens as a table under the logo and name when the pointer has rested on the logo for half a
second: the version, running time, memory, GPU, indexed items and jobs. After five seconds the complete table replaces
it, and both are read again each second. `df_frame_calc_app_info` supplies the rows, here and to the support report
and the agent's `diagnostics`. The bubble follows the tooltip setting. A click on the logo opens Help.

## Subtitles

**Choosing.** Options' subtitle setting is Foreign (the default), Always or Off, and the preferred language is
Options' subtitle language, or the application's language when that is empty. When a video opens
(`session_open_subtitles`), the offers are its embedded subtitle streams, each with its language, title and forced
flag, and the subtitle files beside it; the speech's language is the playing audio stream's. `df_choose_subtitles`
picks:

1. When subtitles are wanted - Always, or Foreign when the speech is in a known language other than the preferred
   one - an unforced offer in the preferred language, or else the only offer, when it names no language and is not
   forced.
2. Failing that, in every mode, Off included, a forced offer in the preferred language.
3. Failing that, none.

The playback menu's Subtitles section lists Off and every offer. A choice made there reopens the video with it
(`df_view_state_change_subtitles`) and holds while the video is shown.

**Subtitle files.** A file beside the video is offered when its name starts with the video's name less its extension,
and its extension is srt, vtt, ass, ssa, smi, sub, idx, sup or mpl2; a `.sub` beside an `.idx` of the same name is
left out. The rest of its name, split at dots, spaces and underscores, may say `forced` or name its language; the
first language named counts (`df_sidecar_subtitle_offers`).

**Decoding.** Embedded subtitles decode on the player's read thread, tagged with the seek's generation, and a seek
drops what came before it. An empty event ends the pictures on show; text without an end lasts 5 s, and a picture
without one an hour. A subtitle file is read whole on the player's thread (`df_decode_subtitle_file`, up to 128 MiB
and 100000 events) and kept across seeks. ASS and SSA are parsed with their styles, and SRT and WebVTT are given an
ASS header, so all text takes one path. A style carries a font, size, colours, outline, bold, italic, an alignment of
1 to 9 and margins; a run within a line carries bold, italic, colour, alignment and a `\pos` position. Pictures (PGS,
VobSub, DVB) are expanded to BGRA8 only as their time nears. The store drops a duplicate event and cuts overlapping
pictures short.

**Rasterising.** After each round of the player's I/O, the events from 2 s behind to 8 s ahead are rasterised outside
the store's lock, embedded events that ended more than 60 s ago are removed, and a result made for a layout that has
since changed is thrown away. Text (`df_render_subtitle_text`) is scaled from the script's play resolution to the
video's, its outline at least a pixel, wrapped at the video's width less the margins, laid out with libdesktop's text
layout in Arial unless its style names a font, outlined by stamping it at 8 offsets, and rasterised to BGRA8.
`df_place_subtitle` puts each on a 3 x 3 grid by its alignment, inside the scaled margins, or at its `\pos`, held
inside the video.

**Drawing.** The picture viewer's overlay - in the media view, the gallery's stack and on the other screen - calls
`df_display_state_draw_subtitles`. It takes the video's size from the shown texture, asks the session for what is on
at that size (a new size clears the bitmaps), and places it on the picture with an 8-dip margin
(`df_place_subtitles_on_picture`): a bitmap that overlaps one placed before it moves above that one in the picture's
lower half and below it in the upper, up to 8 times, and is then mapped from the video onto the picture. Subtitles
keep their place whether or not the media controls show. Each bitmap is uploaded once, kept by its surface, drawn
smoothed and let go once off; with no session, an empty picture or nothing on, all are let go. The view
redraws when the session's subtitle key changes (`df_av_session_subtitles_key`).

## Video decode

FFmpeg decodes video on the player's threads ([threads](design.md#threads)). A software decoder runs a thread for
each core, from 1 to 8, and one that threads by frame is held as well to the frames 192 MiB can hold in flight, from
2 to 8, so 1080p may use eight threads and 8K two. Cover art decodes on one thread, and AV1's software decoder is
libdav1d. Read-ahead holds 24 MiB of frames, from 3 to 16, and the queue never passes 256 items or 32 MiB.

**Presenting.** Frames are timed by the audio clock when there is one. Without one, a stall of more than a second
between presents, or time running backwards, is taken out of the clock, so the video resumes rather than skipping
ahead. A seek within 0.1 s of the last, while that one settles or during a scrub, is merged with it
(`df_should_coalesce_seek_request`), and a settled frame more than half a frame past its target asks for one real
seek. Each new frame replaces the video's texture (`df_av_session_update_texture`); a frame that has not changed is
skipped, and a hardware frame is copied to memory first.

**To a texture.** `df_av_scaler_presentable_surface` makes a frame NV12 when it is 8-bit 4:2:0, P010 when it is
10-bit 4:2:0, and BGRX8 otherwise; NV12 and P010 also need YUV textures allowed and an even
size, as Direct3D does. HDR is always BGRX8, tone mapped as it is converted, because a libdesktop texture converts its
planes with their matrix alone. An interlaced frame is deinterlaced into two pictures (`df_av_deinterlace_field`). Its
colour matrix is the one the stream states, or else BT.2020 for BT.2020, PQ or HLG video, BT.709 for video 1280 wide
or more than 576 high, and BT.601 below that; the range is limited unless the stream says full.

## Video playback

The audio clock drives the pictures where sound is available. While playing, the decode worker releases queued
pictures superseded by a newer picture already reached by that clock, keeping one current picture and the future
read-ahead. Queue eviction shares the presentation lock with UI selection, so it cannot change the front between
the presenter's inspection and removal. The worker wakes when a queued picture becomes superseded, without waiting
for the UI's next turn.
A busy UI therefore drops display frames rather than throttling decoding to its refresh rate. Silent video follows
the monotonic clock through UI stalls too. Paused pictures and seek settling keep their requested frames.

**Catching up.** Before each decode the worker gives the decoder the clock's position
(`df_av_format_decoder_set_video_deadline`). A picture already a frame behind it leaves the decoder before it is
copied or converted, which is most of a picture's cost, though one is kept every `DF_AV_CATCH_UP_MAX_GAP` (0.1 s) so
the picture still moves. While the pictures come out `DF_AV_CATCH_UP_SKIP_LAG` (0.1 s) behind, the decoder also skips
those no other picture refers to (`AVDISCARD_NONREF`). A decode that falls behind therefore drops frames and keeps to
the audio rather than playing slowly. Thumbnails, paused pictures, scrubbing and seek settling set no deadline.

## Hardware video

Windows decodes video through D3D11VA when `df_av_can_use_hw` allows it: Options' two hardware switches on
(`use_d3d11va`, `use_gpu`), no `-no-gpu`, and no hold on the GPU from a recovery run (`sys_guard_suppressed`). It is
asked as each video opens, so a change applies to the next video. Linux decodes in software: its hardware target
names no device (`df_av_platform_hw_decode_target`).

| Codec | Decoded in hardware at |
| --- | --- |
| H.264, MPEG-2, VC-1, WMV3 | 8-bit 4:2:0 |
| HEVC, VP9, AV1 | 8-bit and 10-bit 4:2:0 |

Other formats - 10-bit or 4:2:2 H.264, 4:2:2 HEVC - decode in software from the start (`df_av_hw_decode_eligible`),
a stream whose format the probe did not settle is left for the decoder to answer, and cover art never decodes in
hardware. Every hardware session shares one decode device (`acquire_hw_decode_device`): a device of its own on the
render adapter (`df_av_platform_create_hw_device`), else FFmpeg's default; a device that has been removed is replaced
as the next video opens. It is never the render device: a shared GPU picture still needs a render-side copy, while the
render device's immediate context would queue each decode behind the UI thread's uploads and presents, which wait for
the display's refresh - 4K60 then decoded at about 42 frames a second. `src/platform_win_av.c` asks the device for the codec's
profile, an output format - P010 above 8 bits, NV12 otherwise - and a decoder configuration at the video's size, and
a video it cannot decode logs "no ... hardware decoder at ... - decoding in software". A hardware decoder runs one
thread with the read-ahead's frames and 4 more (`extra_hw_frames`). Progressive pictures use
[libdesktop's device surfaces](../../libdesktop/docs/platform.md) where possible. Even-sized SDR stays NV12/P010:
libdesktop shares the frame and applies YUV conversion in the final render shader. HDR, whose cube is needed, and an
odd-sized picture use the RGB compute path. Device bridges and their render views are pooled. Conversion, scaling and
presentation stay on the GPU. When a device surface cannot be made the copy is pipelined (`df_av_hw_download`): each
picture is copied into one of two staging textures as it is decoded and read out when the next one arrives, or when
the packets run out. This overlaps the copy with decoding; an interlaced picture is copied at once. A decoder that offers no hardware surface falls
back to software and logs "hardware decode refused - decoding ... in software"; a frame that cannot be copied is
logged once.

## HDR video

Video with a PQ or HLG transfer is HDR. Its reference white is 203 nits, and a PQ stream's peak is its MaxCLL, else
its mastering display's maximum, each held to 203-10000 nits, else 1000 nits. swscale maps the signal into BT.709 as
a 33 x 33 x 33 cube: PQ through the BT.2390 roll-off, HLG without one, highlights desaturated, and the output encoded
for BT.1886. HDR10+ metadata is ignored. Eight cubes are cached, and a signal swscale cannot map logs "swscale could
not map this HDR signal". Device surfaces apply the matrix and cube together. For CPU-backed 8- and 10-bit
4:2:0 pictures with hardware playback enabled, `pf_tone_mapper_apply` reads BGRX8 back for layer composition. Unsupported
formats, a refused or lost device, thumbnails and frame grabs use swscale and `tone_map_rows` on the CPU.
For both SDR and HDR the texture table holds a reference to the prepared picture rather than copying its pixels.
The decoder can reuse that picture only when the last texture and presenter have let it go.

## HDR stills

An HDR still is shown as SDR. Only Edit asks to keep HDR or 16 bits (`keep_hdr`, `allow_16bit`), so any other decode
of an HDR still is tone-mapped to SDR, its reference white at 203 nits (`LF_SDR_WHITE_NITS`). A gain map is kept for
saving, and the primary picture is shown as SDR. Edit's HDR decode reaches the screen through its HDR description
([colour profiles](#colour-profiles)).

## Colour profiles

Pictures reach the screen as sRGB; neither the monitor's profile nor HDR output is used. A still decoded for display
asks libfiles to map its ICC profile to sRGB (`map_to_srgb`): JPEG, PNG, WebP, PSD and HEIF do, and JPEG XL's display
decode does not. A still that falls back to FFmpeg is shown as sRGB (`df_show_profile_as_srgb`).

`df_file_load_result_to_surface` readies a decode for display: an HDR picture in a wide format goes through its HDR
description (`df_sdr_rendition`), a picture with a profile through the profile (`df_profile_rendition`), and any
other wide picture to 8 bits. Edit keeps the decode as it is, with its HDR description, or its profile where libfiles
can map it (`lf_icc_maps_to_srgb`), and its preview uses the wide forms of the same renditions.

The metadata's ICC block ends with a "Shown" row (`df_metadata_icc_to_info`) that says which applies: "mapped to
sRGB", "as sRGB", "without the profile", or, for an HDR picture, "by its HDR description, not the profile".

## Resilience

Both renderers draw the same picture ([Backends](#backends)), so falling back to the CPU changes speed, not what is
shown, and dialogs and popups are drawn on the CPU always.

**A lost device.** libdesktop reports a lost device once (`PF_SYS_GRAPHICS_DEVICE_LOST`). On Windows it makes a new
device at most twice a run, at least 5 s apart, and after that draws on the CPU for the rest of the run
([platform.md](../../libdesktop/docs/platform.md)). Diffractor answers the report (`on_graphics_device_lost`) by
freeing what lived on the device (`df_frame_free_graphics_resources`): the shown pictures' and the collage's
textures, the pictures kept for going back, and every item's cached surface. The gallery stages its visible
thumbnails again, and the window lays out and redraws. The shown pictures keep their decoded surfaces and are drawn
again, and zoom's scale and centre are untouched.

**The crash guard.** libdesktop marks a run as drawing on the GPU before it makes the device and clears the mark with
the first frame presented; a run that finds the mark draws on the CPU, and an agent session reads and writes none
([platform.md](../../libdesktop/docs/platform.md)). Diffractor adds a mark for hardware video decode
(`SYS_GUARD_HW_VIDEO_DECODE`), set when the first hardware session opens and cleared when the last closes. A run that
finds it (`apply_gpu_crash_guard`) turns hardware video decode off in the settings, keeping GPU drawing, logs
"Previous run crashed during hardware video decode - disabling HW video decode (GPU rendering kept)", and clears both
marks. A recovery run keeps hardware decode off too (`sys_guard_suppressed`), and safe start turns both hardware
settings off ([crash-loop protection](design.md#crash-loop-protection)).

**A failed decode.** A still that will not load is tried three times, and then shows an empty frame, never its
thumbnail; the log says why ([Image budgets](#image-budgets)). A RAW whose whole read fails keeps its preview. A tune
or a video that cannot be opened shows its document instead ([Presentation](#presentation)). A hardware decoder that
is refused gives way to software, and a hardware decode device that has been removed is made again
(`acquire_hw_decode_device`).

## Where this lives

| Part | Where |
| --- | --- |
| The renderer asked for, the windows, a lost device, the crash guard | `src/app.c` |
| Command-line switches | `src/app_command_line.c` |
| Hardware, YUV and subtitle settings | `src/app_settings.c`, `src/view_options.c` |
| Texture states: decode, upload, failure, release | `src/model.h`, `src/model_selection.c` |
| The pictures kept for going back, hardware decode allowed | `src/model.c` |
| Budgets and the step from a load to a surface | `src/files.c`, `src/files_update.c` |
| Presentation kinds, the gallery's thumbnail textures | `src/view_items.c` |
| The media view and the picture viewer's feed | `src/view_media.c` |
| Drawing subtitles | `src/model_display.c` |
| Subtitle offers, choice, parsing, rasterising and placing | `src/av_subtitle.h`, `src/av_subtitle.c` |
| The player: sessions, presenting, upload | `src/av_player.h`, `src/av_player.c` |
| Decoding: threads, read-ahead, matrices, hardware eligibility | `src/av_format.h`, `src/av_format.c` |
| Frames to textures, HDR cubes | `src/av_format_convert.c`, `src/av_deinterlace.c` |
| D3D11VA; no hardware decode on Linux | `src/platform_win_av.c`, `src/platform_linux_app.c` |
| The visualiser | `src/ui_music.c`, `src/av_visualizer.c` |
| SID, tracker, C64 and panorama views | `src/ui_sid.c`, `src/ui_tracker.c`, `src/ui_c64.c`, `src/ui_panorama.c` |
| The globe | `src/render_globe.h`, `src/render_globe.c`, `src/view_explore.c` |
| The sidebar's charts and globe, the logo | `src/app_sidebar.h`, `src/app_sidebar.c` |
| The plasma | `src/ui_plasma.h`, `src/ui_plasma.c`, `src/app_toolbar.c` |
| HDR stills: what a decode keeps | `src/files.c`, `src/files_update.c`, `src/files_heif.c`, `src/files_jxl.c` |
| The ICC block's Shown row | `src/metadata.c` |
| Backends, surfaces, textures and the draw list | [draw.md](../../libdesktop/docs/draw.md) |
| Windows, the device, its recovery and the GPU guard | [platform.md](../../libdesktop/docs/platform.md) |
