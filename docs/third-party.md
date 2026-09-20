# Third-Party Dependencies

This document owns the dependency inventory, upstream sources, licensing, vendoring policy, and the integration
constraints an upgrade must preserve. [dd-dependencies.json](../cmake/dd-dependencies.json) pins what Diffractor fetches
and the sibling libraries' commits, and each sibling's own `cmake/dd-dependencies.json` pins what that sibling fetches;
those pins are authoritative. CMake owns the exact compiled source lists, and each wrapper's behaviour belongs to its
subject document.

## Licensing

Diffractor's own licence is stated in the [README](../README.md#license): its code, libdesktop and libfiles are MPL-2.0,
apart from the files libfiles ports from libexif and libiptcdata, which keep LGPL-2.1-or-later; lib64 and libmug are
MIT. libheif and libde265 are LGPL-3.0-or-later, FFmpeg is LGPL-2.1-or-later, and LibRaw is LGPL-2.1 or CDDL-1.0, at the
distributor's choice. All of them are linked statically, so a released binary carries their obligations. Before
distributing a binary:

- Ship the licence texts beside it. Every package - the installers, the portable ZIPs, the Store package, the Debian
  package and the Flatpak - carries Diffractor's [LICENSE](../LICENSE), and from [licences](../licences) the
  LGPL-3.0, the GPL-3.0 it incorporates, the LGPL-2.1, libaom's BSD-2-Clause licence and the AOM Patent License 1.0,
  libfacedetection's BSD-3-Clause licence for the YuNet weights, and the Apache-2.0 for the SFace weights libmug
  compiles in, plus the libtiff and X3F notices. The texts stay out of the repository root and out of a top-level
  `LICENSES` folder, where GitHub would read them as Diffractor's own licence.
- Let its users relink it with modified versions of the LGPL libraries (LGPL-2.1 section 6, LGPL-3.0 section 4): provide
  the corresponding source of their exact revisions, including changes, and the application source and build scripts or
  object files needed to rebuild it. A link to the latest source alone is not a relinking package.
- Permit modification for the recipient's own use, and reverse engineering to debug those modifications.

FFmpeg is configured without GPL, version-3 or nonfree components (`CONFIG_GPL`, `CONFIG_VERSION3` and `CONFIG_NONFREE`
are 0), so it remains usable under LGPL-2.1. Enabling a GPL component changes the outbound licence of the combined
binary and is not an ordinary build option. Linux's FFmpeg also carries two encoders, for the movies Linux writes
([movie](movie.md#7-rendering)): libaom's AV1, whose licence and patent licence every package carries, and FFmpeg's own
AAC, which is LGPL like the rest of it. Neither is a GPL, version-3 or nonfree component. AAC's patents are licensed
rather than granted royalty free, so a Linux build settles them before it is published. The Flatpak also ships libmtp,
LGPL-2.1-or-later, as a shared library its manifest builds from the release archive; everything else it loads is the
Flatpak runtime's.

`lib64::roms`, which Diffractor links, carries the Commodore 64's KERNAL, BASIC and character ROM images; lib64's build
records them as their copyright holders', outside lib64's MIT licence.

A dependency or model with non-commercial terms, no redistribution grant, or incompatible additional restrictions cannot
ship. Every dependency keeps the licence and notices its exact upstream version requires; the licence file in its pinned
archive is the authority.

## Vendoring

Nothing is vendored. The sibling libraries are fetched at the commits
[dd-dependencies.json](../cmake/dd-dependencies.json) pins, or built from their sibling checkouts when `DD_SIBLINGS` is
on, as it is by default, and the checkout is present ([dd](../../dd/docs/build.md#dependencies)). Every other dependency
is an archive a manifest pins by SHA-256 - skcms, which makes none, by commit: Diffractor's own manifest,
or the `cmake/dd-dependencies.json` of libfiles, libdesktop or libmug for a library one of
them fetches. Assets live in their consuming tree. Owned CMake modules under `cmake/vendored/` select each library's
sources and definitions and keep beside them the configuration headers a library's own build would have generated;
`diffractor_apply_vendored_policy`, in [DiffractorCompilerPolicy.cmake](../cmake/DiffractorCompilerPolicy.cmake), gives
each its compiler policy.

Fetched source is upstream material, never patched where it lands, and Diffractor keeps no fork of a dependency. Keep
Diffractor's changes in wrappers and CMake modules; a configuration header kept in `cmake/vendored/` is part of its
library's upgrade checklist.

Two libraries may instead come from the system, through pkg-config, for bringing a new platform up: SQLite (`sqlite3`,
`DIFFRACTOR_SYSTEM_SQLITE`) and libarchive (`libarchive`, `DIFFRACTOR_SYSTEM_ARCHIVE`), or both with
`DIFFRACTOR_PREFER_SYSTEM`. All three options are off by default
([DiffractorDependency.cmake](../cmake/DiffractorDependency.cmake)), and nothing ships that way. FFmpeg is never taken
from the system: libfiles builds the shared configuration, while a distribution's copy is configured otherwise and a GPL component in it would change the
outbound licence.

On Linux the build also links the system's Pango, fontconfig, FreeType, libcurl, libcrypto and libmtp, and loads SDL3's
display and audio backends while it runs; [linux](linux.md#debian-package) says what the Debian package depends on.

## Dependency Inventory

Update this table with each pin. A snapshot is an exact upstream commit, not a moving `main` branch or the API version
left in its headers. *Fetched* is pinned in [dd-dependencies.json](../cmake/dd-dependencies.json) and built by a module
in `cmake/vendored/`; *libfiles*, *libdesktop* or *libmug* is pinned in that library's own `cmake/dd-dependencies.json`
and built by its recipe; *sibling* is a commit in [dd-dependencies.json](../cmake/dd-dependencies.json), fetched by its
`cmake/Diffractor*.cmake` module, and its `../<name>` checkout is built instead when `DD_SIBLINGS` is on and the
checkout is present. libfiles builds each of its libraries as `libfiles::<name>`, which
[CMakeLists.txt](../CMakeLists.txt) also names `diffractor::<name>` for the codecs and tests that link it. Archives are
pinned by SHA-256.

| Library | Release or snapshot | Location | Type | Licence | Upstream, and what it is here |
| --- | --- | --- | --- | --- | --- |
| Brotli | 1.2.1 | libfiles | Release archive | MIT | [google/brotli releases](https://github.com/google/brotli/releases): its C decoder and encoder. libfiles' arena-backed adapter, [brotli.c](../../libfiles/src/brotli.c), reads JPEG XL's compressed metadata boxes with it, and libjxl links it |
| bzip2 | 1.0.8 | libfiles | Release archive | bzip2's own BSD-style licence | [Sourceware](https://sourceware.org/bzip2/downloads.html), built unchanged by [bzip2.cmake](../../libfiles/cmake/media/bzip2.cmake); FFmpeg and minizip-ng link it, and libarchive on Windows |
| dav1d | 1.5.5 | libfiles | Release archive | BSD-2-Clause | [VideoLAN](https://code.videolan.org/videolan/dav1d), with libfiles' configuration and bitdepth-template wrappers ([dav1d](#dav1d)); libheif and FFmpeg's software AV1 decoder link it |
| Adobe DNG SDK | 1.7.1 build 2835 | libfiles | Release archive | Adobe DNG SDK licence | [Adobe source archive](https://download.adobe.com/pub/adobe/dng/dng_sdk_1_7_1_2835_20261208.zip): `dng_sdk/source/` - every source but the SDK's XMP backend, which libfiles' [dng_xmp_sdk.cpp](../../libfiles/src/dng_xmp_sdk.cpp) replaces - with the `RawEnvironment.h` kept in libfiles' `cmake/dng/`. LibRaw reads DNGs through it (`USE_DNGSDK`), and it links zlib-ng and libjxl |
| FFmpeg | `48f73e9288ad2883b385ba10d1473cc4ab02d67e`, upstream `master` of 2026-12-04 | libfiles | Upstream commit archive | LGPL-2.1-or-later | [FFmpeg/FFmpeg](https://github.com/FFmpeg/FFmpeg). [FFmpeg.cmake](../../libfiles/cmake/media/FFmpeg.cmake) drives its configure and make on Linux, and [ffmpeg_msvc.cmake](../../libfiles/cmake/media/ffmpeg_msvc.cmake) builds it on Windows with the configuration its configure generated, kept in libfiles' `cmake/media/ffmpeg-windows/` ([FFmpeg](#ffmpeg)) |
| Highway | 1.4.0 | libfiles | Release archive | Apache-2.0 or BSD-3-Clause | [google/highway releases](https://github.com/google/highway/releases), which libjxl uses |
| lib64 | Pinned commit in [dd-dependencies.json](../cmake/dd-dependencies.json) ([DiffractorLib64.cmake](../cmake/DiffractorLib64.cmake)) | Sibling | Commit | MIT; its ROM images their copyright holders' | [lib64](../../lib64/README.md), the Commodore 64 emulator, built over the libdesktop built here. Diffractor links its core (`lib64::lib64`), its ROM images (`lib64::roms`), its SID renderer (`lib64::sid`) and its host library (`lib64::host`): [av_sid.c](../src/av_sid.c) plays SID tunes through the renderer, [files_update.c](../src/files_update.c) reads a tune's header and lists a disk's, tape's, cartridge's or program file's contents, and [model.c](../src/model.c) and [ui_c64.c](../src/ui_c64.c) run their programs through the host library's session |
| libaom | 3.15.3 | libfiles | Release archive | BSD-2-Clause and the AOM Patent License 1.0 | [AOMedia releases](https://storage.googleapis.com/aom-releases/), signed with AOMedia's release key. Its encoder alone, with the configuration its own CMake generated, in libfiles' `cmake/aom/` ([libaom](#libaom)): libheif's AV1 encoder, which libfiles writes AVIF with, and on Linux FFmpeg's, which writes the movies Render and the recorder make |
| libarchive | 3.8.12 | Fetched | Release archive | BSD-2-Clause, some files under other terms | [libarchive releases](https://github.com/libarchive/libarchive/releases); [archive.cmake](../cmake/vendored/archive.cmake) builds it unchanged, its CRC32 and umask helpers included, with the configuration its configure produced for each platform kept in `cmake/vendored/archive-windows/`, `archive-linux/` and `archive-macos/`. [files_update.c](../src/files_update.c) lists an archive's entries with it; it links zlib-ng and liblzma, and bzip2 on Windows |
| libde265 | 1.1.3 | libfiles | Release archive | LGPL-3.0-or-later | [strukturag/libde265 releases](https://github.com/strukturag/libde265/releases), with the `config.h` and `de265-version.h` its own build generates: libheif's HEVC decoder where FFmpeg's is not named |
| libdesktop | Pinned commit in [dd-dependencies.json](../cmake/dd-dependencies.json) ([DiffractorLibdesktop.cmake](../cmake/DiffractorLibdesktop.cmake)) | Sibling | Commit | MPL-2.0 | [libdesktop](../../libdesktop/README.md), the C foundation, services and views UI Diffractor is written on. Diffractor links `libdesktop::base`, `libdesktop::text`, `libdesktop::sys`, `libdesktop::web`, `libdesktop::draw`, `libdesktop::draw_native`, `libdesktop::platform` and `libdesktop::ui`; its [design](../../libdesktop/docs/design.md#the-layers) says what each layer supplies |
| libfacedetection | `acf7b254121927e7dced30e233a2e03119f28ea2`, upstream `master` of 2026-06-28 | libmug | Commit archive | BSD-3-Clause | [ShiqiYu/libfacedetection](https://github.com/ShiqiYu/libfacedetection). libmug compiles in its YuNet weights, converted, and runs the network on its own kernels; nothing else of it is built. Its sample photographs are the face tests' ([Faces](#faces)) |
| libfiles | Pinned commit in [dd-dependencies.json](../cmake/dd-dependencies.json) ([DiffractorLibfiles.cmake](../cmake/DiffractorLibfiles.cmake)) | Sibling | Commit | MPL-2.0; its files ported from libexif and libiptcdata LGPL-2.1-or-later | [libfiles](../../libfiles/README.md), shared with ImageWalker: format identification, still-image and audio and video scans, reconciled properties, XMP, EXIF and IPTC, the ICC profile listing, metadata updates, still-image decoding and encoding, and camera raw loading, as its [design](../../libfiles/docs/design.md) describes. Diffractor supplies streams and pixel storage and builds without giflib (`LIBFILES_GIF` off). Diffractor's own code includes libheif's header only to register its FFmpeg decoder plugin, and does not call LibRaw |
| libheif | 1.23.7 | libfiles | Release archive | LGPL-3.0-or-later | [strukturag/libheif releases](https://github.com/strukturag/libheif/releases): its library with the JPEG, libde265, dav1d and uncompressed decoders and the libaom, mask and uncompressed encoders, for libfiles' HEIF decoder and AVIF encoder. Its FFmpeg decoder plugin is built here from that tree by [DiffractorHeif.cmake](../cmake/DiffractorHeif.cmake) and registered by [files_heif.c](../src/files_heif.c), which names it to libfiles for HEVC images |
| libjpeg-turbo | 3.2.2 | libfiles | Release archive | IJG, BSD-3-Clause and zlib | [libjpeg-turbo releases](https://github.com/libjpeg-turbo/libjpeg-turbo/releases): libfiles decodes, encodes and losslessly turns JPEGs with it, and LibRaw links it. libdesktop's Linux platform decodes JPEGs with the same static library (`LIBDESKTOP_JPEG_TARGET`), and the tests link it |
| libjxl | 0.13.0 | libfiles | Release archive | BSD-3-Clause, with its `PATENTS` grant | [libjxl releases](https://github.com/libjxl/libjxl/releases): its decoder, encoder, colour management and thread runners, with the version and export headers its own build generates; libfiles decodes and encodes JPEG XL with it, and the DNG SDK links it |
| XZ / liblzma | 5.8.5 | libfiles | Release archive | 0BSD | [XZ releases](https://github.com/tukaani-project/xz/releases); [lzma.cmake](../../libfiles/cmake/media/lzma.cmake) builds `src/liblzma/` and `src/common/` unchanged, not the command-line tools, with the `config.h` kept in libfiles' `cmake/media/lzma/`; FFmpeg, libarchive and minizip-ng link it |
| libmtp | 1.1.23 | The Flatpak's manifest | Release archive | LGPL-2.1-or-later | [libmtp releases](https://github.com/libmtp/libmtp/releases): Diffractor reads phones and cameras through it on Linux ([platform_linux_mtp_libmtp.c](../src/platform_linux_mtp_libmtp.c)). [The manifest](../packaging/flatpak/com.diffractor.Diffractor.yml) builds it as a shared library over the runtime's libusb and the Flatpak ships it; a build from source links the system's |
| libmug | Pinned commit in [dd-dependencies.json](../cmake/dd-dependencies.json) ([DiffractorLibmug.cmake](../cmake/DiffractorLibmug.cmake)) | Sibling | Commit | MIT | [libmug](../../libmug/README.md): finds faces and makes each a vector for [faces](faces.md), YuNet and SFace on its own C kernels, SIMD where the processor has it, both networks' weights compiled in ([Faces](#faces)) |
| libopenmpt | 0.8.11 | libfiles | Release archive | BSD-3-Clause | [libopenmpt downloads](https://lib.openmpt.org/libopenmpt/download/), the `.autotools` source release; [openmpt.cmake](../../libfiles/cmake/media/openmpt.cmake) builds it unchanged, with the release's own `svn_version.h` ([libopenmpt](#libopenmpt)). [av_tracker.c](../src/av_tracker.c) plays tracker modules with it, and FFmpeg's libopenmpt demuxer links it |
| libpng | 1.6.59 | libfiles | Release archive | PNG Reference Library License version 2 | [libpng](https://www.libpng.org/pub/png/libpng.html), [upstream tags](https://github.com/pnggroup/libpng/tags): built in C alone, with the `pnglibconf.h` kept in libfiles' `cmake/libpng/`; libfiles decodes and encodes PNGs with it, and the tests link it |
| LibRaw | 0.22.3 | libfiles | Release archive | LGPL-2.1 or CDDL-1.0; X3F BSD-3-Clause | [LibRaw releases](https://github.com/LibRaw/LibRaw/releases): its library, with the DNG SDK (`USE_DNGSDK`), X3F (`USE_X3FTOOLS`) and libjpeg (`USE_JPEG`). libfiles loads raw files with it - their largest preview, or their raw data developed - and scans their metadata; Diffractor links it for libfiles without calling it |
| libtiff | 4.7.2 | libfiles | Release archive | [libtiff licence](../licences/libtiff.txt) | First-page TIFF decoding when FFmpeg cannot read the layout |
| libwebp | 1.6.0 | libfiles | Release archive | BSD-3-Clause, with its `PATENTS` grant | [libwebp tags](https://github.com/webmproject/libwebp/tags): its decoder, encoder, sharpyuv, mux and demux as one library; libfiles decodes WebPs, animated ones among them, and encodes WebPs with it, and the tests link it |
| minizip-ng | 4.2.2 | Fetched | Tag archive | zlib | [minizip-ng releases](https://github.com/zlib-ng/minizip-ng/releases); [minizip.cmake](../cmake/vendored/minizip.cmake) builds it unchanged, the `compat/` API included, with the `mz_config.h` kept in `cmake/vendored/minizip/`, and off Windows the one in `cmake/vendored/minizip-linux/` ahead of it. [util_zip.c](../src/util_zip.c) handles ZIP archives with it; its bzip2 and LZMA streams use those libraries |
| RapidJSON | `297637bc0a0f00dc504dbc1a47ebdaa577f8ae19` | libdesktop | Commit archive | MIT | [Tencent/rapidjson](https://github.com/Tencent/rapidjson). libdesktop's manifest pins it, but nothing fetches it: libdesktop's [txt_json_dtoa.c](../../libdesktop/src/text/txt_json_dtoa.c) is a port of its `dtoa.h`, `diyfp.h`, `ieee754.h` and `itoa.h`, and spells numbers as its Writer does |
| SDL3 | 3.4.22 | libdesktop, on Linux | Release archive | zlib | [libsdl-org/SDL releases](https://github.com/libsdl-org/SDL/releases), linked statically (`SDL3::SDL3-static`) into libdesktop's platform on Linux; the Windows build does not use it |
| SFace | OpenCV Zoo `ba91a3b91d00d76e86540d4013f944bd6b514e39`, `face_recognition_sface_2021dec.onnx` | libmug | Model file | Apache-2.0 | [opencv/opencv_zoo](https://github.com/opencv/opencv_zoo/tree/main/models/face_recognition_sface). libmug converts it as the build runs into the quantized weights it compiles in ([Faces](#faces)) |
| skcms | `074a8d439d75df5bff2746458306f7760ee74dd8` | libfiles | Git commit | BSD-3-Clause | [Skia upstream](https://skia.googlesource.com/skcms/). It makes no releases, and Skia's generated archives differ from one download to the next, so libfiles clones the commit; its baseline, Haswell and Skylake units serve libjxl's colour transforms |
| SQLite | 3.55.0 | Fetched | Amalgamation archive | Public domain | [sqlite.org](https://www.sqlite.org/download.html); [sqlite.cmake](../cmake/vendored/sqlite.cmake) builds the amalgamation unchanged, with Diffractor's compile-time options. Diffractor's databases ([model_db.c](../src/model_db.c), [model_db_faces.c](../src/model_db_faces.c)) and its map-tile cache ([model_tile_cache.c](../src/model_tile_cache.c)) are SQLite's |
| zlib-ng | 2.3.3, zlib-compatible API | libfiles | Release archive | zlib | [zlib-ng releases](https://github.com/zlib-ng/zlib-ng/releases), not stock zlib, with the headers its own build generates; libpng, libarchive, minizip-ng, the DNG SDK and FFmpeg link it, and [util_zip.c](../src/util_zip.c) calls it |

Version traps matter during an audit: zlib-ng's generated `zlib.h` gives `ZLIB_VERSION` as `1.3.1.zlib-ng`, the version
of its compatibility API. Use `ZLIBNG_VERSION` in that header - libfiles' `cmake/zlib-ng/zlib.h` - for zlib-ng, and the
SDK build number for DNG, rather than stale package strings or input templates.

### Build Tools

| Tool | Version | Location | Upstream and retained notice |
| --- | --- | --- | --- |
| NASM | 3.02 | On the path, or fetched while configuring on Windows for x64 or x86 | [NASM Windows archives](https://www.nasm.us/pub/nasm/releasebuilds/3.02/), pinned in [dd-dependencies.json](../cmake/dd-dependencies.json) at the release libfiles pins; BSD-2-Clause, its `LICENSE` in the archive. It assembles the x86 SIMD of FFmpeg's Windows build and of libfiles' libjpeg-turbo, dav1d and libaom |
| 7-Zip Extra | 26.06 | Fetched by `tools/diffractor.ps1` into `tmp\tools\7zip\` | [7-Zip release](https://github.com/ip7z/7zip/releases/tag/26.06): `7zr.exe` unpacks `7z2606-extra.7z`, both pinned in [dd-dependencies.json](../cmake/dd-dependencies.json); its `License.txt` is in the archive |
| SymStore | Installed Windows SDK | `Windows Kits\10\Debuggers\x64\symstore.exe` | The machine-installed SDK, or a per-user SDK administrative image, as [crash](crash.md#3-symbols) describes; a release finds it before it bumps the build number |

`.\dd.ps1` (Windows) and `./dd` (Linux and macOS) are thin local wrappers over `CMakePresets.json`
([dd](../../dd/docs/build.md#the-wrappers)), and `cmake/dependencies.cmake` reads the manifest in CMake.
`tools/diffractor.ps1` packs the portable ZIPs with the release's x86 `7za.exe`, and nothing of 7-Zip ships. SignTool
and SymStore come from the installed Windows SDK. These are build and packaging tools, not media decoders. The Visual
Studio, CMake, Ninja, Windows SDK and NSIS prerequisites are the [README](../README.md#building)'s.

## Upgrade Procedure

1. Identify the exact upstream release or commit and verify its licence.
2. Pin it: the archive's URL and SHA-256, or a sibling library's pushed commit, in
   [dd-dependencies.json](../cmake/dd-dependencies.json), or in the manifest of libfiles, libdesktop or libmug for a
   library one of them fetches. Compare the new release's source inventory with the old one's.
3. Reapply the integration constraints below - a configuration header kept in `cmake/vendored/` is brought up to the
   release - update the owning CMake module's source list, and update the inventory. Record snapshot commit IDs and DNG
   build numbers, not just a branch or API version.
4. Configure from a clean build directory so removed sources cannot survive as stale objects. In an existing tree the
   manifest is a configure dependency, so a pin change fetches the archive again, and extraction gives the files the
   time they are extracted at (`DOWNLOAD_EXTRACT_TIMESTAMP FALSE`), so existing objects rebuild. On Linux FFmpeg's
   staged source depends on FFmpeg's pin alone, through `third-party/ffmpeg/pin.json` in the build directory: a new
   FFmpeg pin restages it before configure runs, and another library's pin leaves it alone.
5. Build Debug and Release x64, and Release x86 where the dependency has architecture-specific code
   (`python tools\dd.py build --config Release --arch x86`), then run `.\dd.ps1 test` and the library's focused tests
   ([testing](testing.md#the-suite)).
6. Before packaging, configure a clean build directory in an isolated checkout, or pass `-DDD_SIBLINGS=OFF`. Confirm
   that the configure output builds the pinned revisions rather than sibling checkouts, then build and test the release.
   A build against sibling checkouts cannot detect an API the pinned commits are missing.

Build only what the application needs from a fetched archive: not upstream tests, benchmarks, examples or build systems.
CMake source lists are explicit; a file in a fetched archive is not part of Diffractor until a module names it.

## FFmpeg

FFmpeg is upstream [FFmpeg](https://github.com/FFmpeg/FFmpeg), fetched at the commit
[libfiles' manifest](../../libfiles/cmake/dd-dependencies.json) pins and built unpatched. Diffractor and ImageWalker 3.0
enable `LIBFILES_MEDIA` and link its shared media targets; other libfiles consumers leave them off. An upgrade is a new pin and a
regenerated Windows configuration. Diffractor decodes with it - playback, thumbnails, frame extraction, the waveform's
audio and the movie encoder's sources - and describes with it the streams of a file libfiles' scan cannot describe
whole. Edit's lossless edits copy a video's or a sound file's packets with it into a file of the source's own format, or
an MP4 ([file I/O](file-io.md#lossless-video-and-sound-edits)), and on Linux it writes the movies Render and the
recorder make. Every other audio and video read - the container's streams, duration, tags, XMP packet and cover art - is
libfiles' ([metadata](metadata.md)).

Its configuration decides which demuxers, muxers, decoders, parsers and hardware acceleration there are. It builds no
programs, and its one protocol is `file`, so it has no network. It is configured for decode speed rather than size:
without `--enable-small`, which would also strip codec profile names. It decodes software AV1 through libdav1d, built
against libfiles' dav1d; D3D11VA, on Windows, is its only hardware acceleration; its muxers are the formats Edit copies
a file into and the MP4 a movie is written in; and it has no devices. It has no encoders on Windows, where Media
Foundation writes the movies ([platform_win_movie_writer.c](../src/platform_win_movie_writer.c)), and two on Linux, for
[av_movie_writer.c](../src/av_movie_writer.c): libaom's AV1 and its own AAC. libaom is libfiles' build, which configure
finds through a generated `aom.pc`, as it finds libfiles' dav1d through `dav1d.pc`, and it has no decoder, so FFmpeg's
libaom decoder is off and libdav1d stays the software AV1 decoder.

[av_format.c](../src/av_format.c) owns what FFmpeg's answers become: codec names in Diffractor's short form, a pixel
format as chroma and depth, and the coded sample type. iTunes' advisory, which FFmpeg reports from a QuickTime or MP4
file as `rating`, is kept as `itunes_advisory`, out of the rating. Its metadata probe decodes only H.264 key frames.
Audio is converted only through a resampler `swr_init` accepted, which refuses invalid formats and channel layouts.
Tracker modules play through libopenmpt, not FFmpeg ([libopenmpt](#libopenmpt)). Architecture dispatch uses real
compiled kernels or leaves foreign-architecture sources out: no SIMD symbol is answered by a no-op stub.

Windows builds FFmpeg as one archive, `libfiles-ffmpeg`, from the configuration FFmpeg's configure generated for
x64 and for x86, kept in libfiles' `cmake/media/ffmpeg-windows/`; there is no ARM64 configuration. Linux runs FFmpeg's own
configure and make on a copy of the source staged in the build directory, rather than restating its codec inventory in
CMake. FFmpeg takes its version label from `git describe` in its source directory, which inside a Git checkout - a Linux
build tree under Diffractor's `tmp/` - describes that checkout rather than the commit archive, so the pin, not that
label, identifies the upstream snapshot.

### FFmpeg Configuration And Upgrade Checklist

Windows' configuration is what FFmpeg's configure writes for this line, run with MinGW. `config-x64.h` records it as
`FFMPEG_CONFIGURATION`, and x86's differs only in `--arch=x86 --cross-prefix=i686-w64-mingw32-`. Linux's line is
[FFmpeg.cmake](../../libfiles/cmake/media/FFmpeg.cmake)'s.

```sh
<ffmpeg-source>/configure --target-os=mingw32 --arch=x86_64 --cross-prefix=x86_64-w64-mingw32- \
  --enable-cross-compile --enable-runtime-cpudetect --enable-x86asm --disable-inline-asm \
  --enable-w32threads --disable-pthreads --enable-zlib --disable-programs --disable-doc \
  --disable-avdevice --disable-avfilter --disable-dxva2 --enable-libdav1d --disable-network \
  --disable-encoders --disable-muxers \
  --enable-muxer=mov,mp4,ipod,tgp,tg2,matroska,webm,mpegts,avi,asf,flv,mp3,flac,ogg,oga,opus,wav,aiff,adts \
  --disable-devices --disable-filters --disable-protocols --enable-protocol=file
```

- Configure an LF-only export of the source in a separate build directory, with MinGW for the matching target. MinGW has
  no dav1d, so give configure a `dav1d.pc` and a stub library that answers its `dav1d_version` probe, through a
  cross-prefixed `pkg-config`, so the recorded line stays the one above. Do not pass `--enable-small`, and enable no
  GPL, version-3 or nonfree component.
- Keep the `config.h` and `config.asm` dispatchers, which choose by `_M_X64` and `_M_IX86`, and regenerate
  `config-x64.h`, `config-x86.h` and their `.asm` counterparts each from its own configure. MinGW's compiler and C
  library probes are not MSVC's: keep the MSVC overrides - `HAVE_IO_H` 1, `HAVE_UNISTD_H` 0, and `HAVE_ALIGNED_STACK` 0
  on x86. Recover the overrides rather than recalling them: configure the old pin the same way, and what separates its
  raw output from the kept copy is the set to carry, by name, onto the new commit's. Judge each switch the new commit
  adds.
- Set by hand what the cross-configure cannot find among the libraries already linked: `CONFIG_BZLIB`, `CONFIG_LZMA` and
  `CONFIG_LIBOPENMPT` are 1, and libopenmpt also needs `ff_libopenmpt_demuxer` in the generated
  `libavformat/demuxer_list.c`. A switch without a compiled implementation is not support.
- Generate the component headers (`config_components.h` and `config_components.asm`), `libavutil/avconfig.h` and the
  codec, parser, bitstream-filter, demuxer, muxer and protocol lists into libfiles' `cmake/media/ffmpeg-windows/`, at the paths
  FFmpeg includes them by, and check that the files the architectures share agree. Stamp `libavutil/ffversion.h` with
  the upstream revision, as `git-2026-12-04-48f73e9288-diffractor` is. Upstream commits swscale's generated assembly
  macros (`libswscale/x86/uops_macros.asm`), so nothing else is generated.
- Derive source changes from complete `make -Bn` dry runs for both architectures, not an incremental `make -n`. Update
  [ffmpeg_msvc.cmake](../../libfiles/cmake/media/ffmpeg_msvc.cmake): remove deleted sources, and keep the assembly include paths,
  the copies that give assembly sources with colliding names objects of their own, and both `compat/atomics` and
  `compat/atomics/win32` on the include path. Keep
  [ffmpeg_msvc.local.cmake](../../libfiles/cmake/media/ffmpeg_msvc.local.cmake)'s x86 rules: four x86-64-only sources -
  `libavcodec/x86/simple_idct10.asm` and `libswscale/x86/ops_common.asm`, `ops_float.asm` and `ops_int.asm` - are not
  built, and NASM is given `PREFIX`.
- The one Windows archive compiles each shared implementation once, not again through the forwarding sources upstream's
  separate libraries use.
- Compare the two platforms' component sets with [compare_ffmpeg_config.py](../tools/compare_ffmpeg_config.py), which
  reads the Windows headers and those a Linux build of the same checkout generated. A difference not recorded in
  [ffmpeg-config-divergence.txt](../cmake/vendored/ffmpeg-config-divergence.txt) fails it; explain each before
  `--update` records the set again, rather than accepting a changed baseline. A decoder, demuxer, encoder or muxer that
  one platform alone has, but for the movie writer's, is a defect it refuses to record. A working Windows build does not
  verify the Linux configuration.
- Linux's line keeps Windows' disables, muxers and protocol, but not its target, threading, assembly or DXVA2 switches,
  and adds `--disable-autodetect` and `--enable-pic`. With autodetection off it names each library it links -
  `--enable-zlib`, and `--enable-bzlib`, `--enable-lzma`, `--enable-libopenmpt` and `--enable-libdav1d` where those are
  built - and FFmpeg.cmake writes the `.pc` files through which configure finds libfiles' and Diffractor's builds, at
  versions an upgrade moves: libopenmpt 0.8.11, zlib 1.3.1 for zlib-ng, dav1d 1.5.5 and aom 3.15.3. Where libfiles'
  libaom is built it adds the movie writer: `--enable-libaom`, `--enable-encoder=aac,libaom_av1` after
  `--disable-encoders`, and `--disable-decoder=libaom_av1`, because libfiles builds libaom's encoder alone and a libaom
  decoder in libavcodec would call a decoder interface that archive does not have. The two encoders, and what they
  select, are `MOVIE_WRITER` in compare_ffmpeg_config.py. An upgrade proves the writer with the `*movie*` and
  `*recording*` tests on Linux ([testing](testing.md#filters)).
- Prove decoding and the metadata probe through the application's tests: the metadata, video, audio and format tests,
  then the whole suite. Do not answer a missing assembly implementation with an empty symbol, or drop a decoder, to make
  the link pass.

## Image And Archive Libraries

Image decoders and encoders, compression libraries, SQLite and archive readers are built by their owned CMake modules:
Diffractor's in `cmake/vendored/`, and libfiles' in its own `cmake/`. One configuration serves x86 and x64 where one
source tree builds both. The application's wrappers are the only boundary for errors, allocation limits, pixel formats
and cancellation: no library callback escapes those contracts.

An upgrade that changes a format's metadata, orientation, colour, alpha or malformed-input behaviour needs that format's
tests, not only a compile. A libheif upgrade is held by the whole HEIF sweep in
[test_files_2.c](../tests/test_files_2.c), "Should decode HEIFs as load_heif did". It decodes every HEIF-family file
among the fixtures, the formats folder and the files it generates, whole, cut short and corrupted - 2347 recorded
outcomes - with dav1d held to SSE2, SSSE3 and SSE4.1 on x64 and x86, and there the outcomes' checksum must match the
record taken with libheif 1.23.7. Every complete file keeps its outcome, and a damaged input's outcome changes only with
the record taken again and the change explained.

### Source Subsets And Generated Files

| Dependency | Integration that an import must preserve |
| --- | --- |
| libfiles, libdesktop, lib64, libmug | A new commit in [dd-dependencies.json](../cmake/dd-dependencies.json), pushed to the library's own repository first. test_metadata's tests of libfiles' XMP - every packet parsed or refused, whole and cut short, and every packet it writes read back - must pass, and the behaviour [metadata](metadata.md) describes must hold; [file I/O](file-io.md) owns the write path and its rollback. A successful build proves none of them. |
| libpng / zlib-ng | Upgraded in libfiles: a new archive pin, with the headers their own builds generate - libpng's `pnglibconf.h` in libfiles' `cmake/libpng/`, and zlib-ng's `zlib.h`, `zconf.h` and `zlib_name_mangling.h` in its `cmake/zlib-ng/` - brought up to the release. The upstream source lists show added or removed units; zlib-ng's per-instruction-set sources need their compiler flags. libpng is built in C alone; turning on its SIMD filters is a change to measure, not part of an upgrade. |
| libheif / libde265 | Upgraded in libfiles: a new archive pin, with the headers their own builds generate - libheif's `heif_version.h` in libfiles' `cmake/libheif/libheif/`, and libde265's `config.h` and `de265-version.h` in its `cmake/libde265/libde265/` - brought up to the release. Keep static linkage, the selected decoders, the libaom encoder and libde265's platform configuration, and enable no other encoder or plugin: x265, an HEVC encoder, is GPL. Keep libheif's FFmpeg decoder plugin, which [DiffractorHeif.cmake](../cmake/DiffractorHeif.cmake) builds as `diffractor_heif_ffmpeg` from libfiles' libheif tree, with [decoder_ffmpeg_c.h](../cmake/vendored/heif-ffmpeg/decoder_ffmpeg_c.h) included first to give `get_decoder_plugin_ffmpeg` C linkage: [files_heif.c](../src/files_heif.c) registers it and names it for HEVC images, which it decodes faster than libde265 and, unlike libde265's 32-bit build, bit-exactly. |
| libjpeg-turbo | Upgraded in libfiles: a new archive pin, with the configuration its `cmake/libjpeg-turbo/` keeps - `msvc/`, `gcc/`, `jversion.h` and `arm/neon-compat.h` - brought up to the release. The upstream source lists show added or removed units; keep the 12-bit and 16-bit builds of its sources. |
| libjxl / Highway / Brotli | Upgraded in libfiles: a new archive pin, with the version and export headers libjxl's own build generates, in libfiles' `cmake/jxl/include/jxl/`, brought up to the release. The upstream source lists show added or removed units; keep libjxl's Highway, Brotli and skcms. An upgrade runs the JPEG XL tests in Release, "Should scan jxl metadata" among them. |
| liblzma | A new archive pin in libfiles. Keep its `cmake/media/lzma/config.h`, Windows' configure output, and the `MYTHREAD_POSIX` that [lzma.local.cmake](../../libfiles/cmake/media/lzma.local.cmake) sets off Windows. Build `src/liblzma/` and `src/common/`, not the command-line tools or the `xzgrep`, `xzdiff`, `xzless` and `xzmore` scripts, which are GPL-2.0-or-later. |
| libarchive | A new archive pin. Keep the configuration `PLATFORM_CONFIG_H` names - `config_windows.h`, `config_linux.h` and `config_macos.h`, in `cmake/vendored/archive-windows/`, `archive-linux/` and `archive-macos/` - and bring each up to the release's configure output for its platform. Keep the crc32, cryptor, digest, hmac and umask sources; the crypto selection - `ARCHIVE_CRYPTO_WIN` and its per-digest switches on Windows, OpenSSL on Linux and libSystem on macOS; and off Windows `HAVE_WAITPID`, `HAVE_FCNTL` and `filter_fork_posix.c`. A build without them still succeeds, without encryption or the external filters. Windows leaves `HAVE_FCNTL` undefined: it has no `fcntl()`. No XML parser is configured, so nothing needs Expat or libxml2, and libarchive reads no xar archive. |
| minizip-ng | A new archive pin. Keep `cmake/vendored/minizip/mz_config.h`, Windows', and `cmake/vendored/minizip-linux/mz_config.h`, which builds off Windows in its place, and bring each up to the release's `mz_config.h.cmakein`. Keep its zlib-style compatibility API, in `compat/`, and its crypto: `mz_crypt_winvista.c` on Windows, `mz_crypt_apple.c` on macOS and `mz_crypt_openssl.c` elsewhere. |
| LibRaw / DNG SDK | Upgraded in libfiles: a new archive pin each, with the `RawEnvironment.h` in libfiles' `cmake/dng/` kept. Keep libfiles' [raw_libraw.cpp](../../libfiles/src/raw_libraw.cpp) the one file that calls LibRaw and the DNG SDK. Build only the SDK's `dng_sdk/source/`, not Adobe's bundled copies of libraries libfiles owns. The SDK's `dng_xmp_sdk.cpp` is not built: libfiles' [dng_xmp_sdk.cpp](../../libfiles/src/dng_xmp_sdk.cpp) implements the SDK's `dng_xmp_sdk.h` over libfiles' XMP model in its place, so an upgrade that changes `dng_xmp_sdk.h` or `dng_xmp_sdk.cpp` carries the change there: the XMP prefixes `InitializeSDK` registers, which faults each call reports, swallows or throws, and the toolkit utilities it reproduces. The SDK is built with `qDNGXMPFiles=0` and `qDNGXMPDocOps=0`, because that backend has neither XMPFiles nor `SXMPDocOps`. |
| skcms | Upgraded in libfiles: a new commit pin. Keep the baseline, Haswell (AVX2) and Skylake (AVX-512) transform units and each compiler's instruction-set flags for them. Validate ICC transforms, not only the compile. |

### dav1d

Upgraded in libfiles, whose `cmake/dav1d/` holds its configuration and [dav1d.cmake](../../libfiles/cmake/dav1d.cmake)
its sources. Keep the four files that compile upstream's template sources at 8 and 16 bits (`tmpl8.c`, `tmpl8b.c`,
`tmpl16.c` and `tmpl16b.c`), and reconcile their include lists with upstream's source inventory. Every build with NASM,
on x86-64 and x86, takes `x86/config.h`, which chooses x86-64 by `_M_AMD64`, with `asm-windows/config.asm` for Windows'
object formats or `asm-elf/config.asm` for ELF: a single-architecture Meson output in their place breaks the other
build. Under GCC, which does not define `_M_AMD64`, that configuration takes dav1d's 32-bit C paths beside the 64-bit
assembly, and decodes on one thread, as dav1d.cmake records. `aarch64/config.h` serves the aarch64 assembly GCC and
Clang build on Linux and Apple's platforms, and `generic/config.h` builds dav1d's C alone everywhere else. Keep the
release string in `vcs_version.h`.

### libaom

Upgraded in libfiles, whose `cmake/aom/` holds its configuration and [aom.cmake](../../libfiles/cmake/aom.cmake) its
source lists: generate both again with the release's own CMake, run as that file's header records, and reconcile the
lists with the release's. Verify the new archive's signature against AOMedia's release key, and bring
[libaom-BSD-2-Clause.txt](../licences/libaom-BSD-2-Clause.txt) and
[AOM-Patent-License-1.0.txt](../licences/AOM-Patent-License-1.0.txt) up to the release's `LICENSE` and `PATENTS`. An
upgrade runs libfiles' AVIF tests and the `*AVIF*` tests here, in Release, on x64 and x86: the x86-64 build takes
libaom's SIMD, and the x86 one its C alone. On Linux the same archive is FFmpeg's AV1 encoder for the movie writer: an
upgrade runs the `*movie*` tests there too, and moves the version FFmpeg.cmake gives configure's `aom.pc` with libfiles'
pin. The writer asks libaom for its real-time usage at speed 7 to 10, by the pixels a second it encodes; a speed above
8, which FFmpeg's `cpu-used` option does not take, reaches libaom through `aom-params`.

### libopenmpt

A new archive pin, of the `.autotools` source release. [openmpt.cmake](../../libfiles/cmake/media/openmpt.cmake) builds
`common/`, `libopenmpt/`, `sounddsp/` and `soundlib/`, with the source root, `common/` and `src/` on the include path;
`common/version.cpp` takes the release's `build/svn_version/svn_version.h`. Build no player plugins or test programs
into the library. [av_tracker.c](../src/av_tracker.c) plays tracker modules through libopenmpt's C interface and its
interactive extension, so libopenmpt is required on both platforms, and a module opens through
`df_tracker_tune_render_create`, not FFmpeg's libopenmpt demuxer. That demuxer is still built on both platforms: both
FFmpeg recipes name the fetched tree, so libfiles' [media.cmake](../../libfiles/cmake/media.cmake) acquires
libopenmpt and liblzma before its recipes run.

## Faces

libmug owns face detection and recognition: the networks, their pins and their conversion. libfacedetection's YuNet
weights and the OpenCV Zoo's SFace are converted as libmug's build runs, by its `tools/models.py`, which needs a Python
3 interpreter and its standard library alone, and run on libmug's own kernels. libmug's
[design](../../libmug/docs/design.md), under "The networks", says how each is stored, and its tests hold its detector to
libfacedetection's and its vectors to OpenCV's FaceRecognizerSF. Upgrading either network is libmug's change; here it
keeps these:

- The face tests read libfacedetection's sample photographs from the archive libmug fetches, at
  `mobile/Android/FaceDetection/app/src/main/assets/`. [CMakeLists.txt](../CMakeLists.txt) gives the tests that
  archive's folder as `df_test_facedetection_folder`, and [test_faces.c](../tests/test_faces.c) and
  [test_mcp_session.py](../tools/test_mcp_session.py) append the path: an upgrade that moves the photographs moves it in
  both.
- A new network moves libmug's model id (`mug_model_id`), and with it `df_faces_model_id`, which every face record
  carries: a record from another model keeps its boxes, but its face hashes are compared with nothing
  ([faces](faces.md#32-the-scan)).

## Assets

The Fluent UI icon font and its generated code-point table are one versioned asset.
[fluent_icons.py](../tools/fluent_icons.py) maps Diffractor's icon names onto Fluent's and generates the code points in
[app_icons.h](../src/app_icons.h) from the font's own mapping file, `FluentSystemIcons-Resizable.json`; a code point is
never edited by hand.

| Asset | Location | Upstream, and the rule for updating it |
| --- | --- | --- |
| Fluent UI System Icons | `src/Res/FluentSystemIcons-Resizable.ttf`, embedded as `icon_font` | [microsoft/fluentui-system-icons](https://github.com/microsoft/fluentui-system-icons), MIT. Take the font and its JSON from one revision and regenerate [app_icons.h](../src/app_icons.h). The font's internal version, 1.0, is not a release, and the font carries no licence string |
| Location data | `exe/location-countries.txt`, `exe/location-states.txt` and `exe/location-places.txt` | [GeoNames](https://download.geonames.org/export/dump/), CC BY 4.0, with country names in other languages from mledoze's [countries](https://github.com/mledoze/countries), ODbL, made by [generate_locations.py](../tools/generate_locations.py); `.\dd.ps1 loc` makes the three again, as a set |
| Spelling dictionaries | `exe/dictionaries/en_US.aff` and `en_US.dic`, in ISO-8859-1 | The repository records neither their upstream nor their licence. The Windows packages and the Linux install carry them, but nothing reads them: [util_spell.c](../src/util_spell.c) checks spelling through libdesktop's `pf_spell`, which is the system's checker on Windows and macOS, and Linux has none. A replacement keeps its provenance, encoding, paired affix file and notices |

Location data and dictionaries are packaged data, not source dependencies, and the same redistribution rule applies to
them. The packages carry none of these assets' notices.

## Where this lives

- [dd-dependencies.json](../cmake/dd-dependencies.json): the pins, and
  [DiffractorFetch.cmake](../cmake/DiffractorFetch.cmake), which fetches them.
- [DiffractorLibdesktop.cmake](../cmake/DiffractorLibdesktop.cmake),
  [DiffractorLibfiles.cmake](../cmake/DiffractorLibfiles.cmake), [DiffractorLib64.cmake](../cmake/DiffractorLib64.cmake)
  and [DiffractorLibmug.cmake](../cmake/DiffractorLibmug.cmake): the sibling libraries, fetched at their pins or built
  from their checkouts. [DiffractorHeif.cmake](../cmake/DiffractorHeif.cmake) and `cmake/vendored/heif-ffmpeg/`:
  libheif's FFmpeg decoder plugin.
- `cmake/vendored/`: each fetched library's recipe, source selection, definitions and kept configuration.
  [DiffractorDependency.cmake](../cmake/DiffractorDependency.cmake): the system-library options;
  [DiffractorCompilerPolicy.cmake](../cmake/DiffractorCompilerPolicy.cmake): the compiler policy each library gets.
- [FFmpeg.cmake](../../libfiles/cmake/media/FFmpeg.cmake): FFmpeg on Linux, its configure line and the `.pc` files it reads.
  [ffmpeg_msvc.cmake](../../libfiles/cmake/media/ffmpeg_msvc.cmake) and
  [ffmpeg_msvc.local.cmake](../../libfiles/cmake/media/ffmpeg_msvc.local.cmake): the Windows archive's sources, assembly and x86
  exclusions; libfiles' `cmake/media/ffmpeg-windows/`: the configuration FFmpeg's configure generated for Windows.
- [compare_ffmpeg_config.py](../tools/compare_ffmpeg_config.py) and
  [ffmpeg-config-divergence.txt](../cmake/vendored/ffmpeg-config-divergence.txt): the two FFmpeg configurations
  compared. [fluent_icons.py](../tools/fluent_icons.py) and [generate_locations.py](../tools/generate_locations.py): the
  generated assets.
- Diffractor's wrappers: [files.c](../src/files.c), with [files_heif.c](../src/files_heif.c),
  [files_jxl.c](../src/files_jxl.c) and [files_raw.c](../src/files_raw.c), decoding through libfiles;
  [av_format.c](../src/av_format.c), [av_tracker.c](../src/av_tracker.c), [av_sid.c](../src/av_sid.c) and
  [av_movie_writer.c](../src/av_movie_writer.c), media; and [files_update.c](../src/files_update.c),
  [metadata.c](../src/metadata.c), [util_spell.c](../src/util_spell.c) and [util_zip.c](../src/util_zip.c).
- [test_files.c](../tests/test_files.c), [test_files_2.c](../tests/test_files_2.c),
  [test_metadata.c](../tests/test_metadata.c), [test_av.c](../tests/test_av.c), [test_av_2.c](../tests/test_av_2.c),
  [test_text.c](../tests/test_text.c), [test_util.c](../tests/test_util.c), [test_faces.c](../tests/test_faces.c) and
  [test_faces_2.c](../tests/test_faces_2.c): the format, metadata, media, text, face detection and face recognition
  tests.
- `Copy-LicenceTexts` in [diffractor.ps1](../tools/diffractor.ps1), [diff.nsi](../installer/diff.nsi),
  [DiffractorLinuxInstall.cmake](../cmake/DiffractorLinuxInstall.cmake) and the
  [Flatpak manifest](../packaging/flatpak/com.diffractor.Diffractor.yml): the eight licence texts each package carries.
