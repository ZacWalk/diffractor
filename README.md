# Diffractor
[![CI](https://github.com/ZacWalk/diffractor/actions/workflows/windows.yml/badge.svg)](https://github.com/ZacWalk/diffractor/actions/workflows/windows.yml)

Free, high-performance photo, video and audio organizer for Windows. Optimized for speed and local
file control—no cloud storage or subscriptions required. A Linux beta is built as a Flatpak and as a Debian
package; see [docs/linux.md](docs/linux.md).

![Diffractor screenshot](screenshot.webp)

## Features

| Category | Capabilities |
|----------|-------------|
| **Viewing** | Unified photo/video/audio playback; native support for most formats including RAW; Commodore 64 SID tunes, with a voice-by-voice SID monitor, and tracker modules, with a pattern monitor; C64 disks, tapes, cartridges and programs run in a built-in Commodore 64 emulator |
| **Zoom** | One scale-and-center model across mouse, keyboard, wheel, and touch; hold to inspect, an overview navigator, and linked side-by-side magnification |
| **Search** | Instant metadata-based search (tags, location, camera data, RAW, HDR and animation, and the files on a C64 disk) via local indexing |
| **Places** | Photos and videos placed from GPS alone, searchable by place, city, state, country, or distance, with map and visit-derived grouping; Explore shows the whole collection on a globe beside a timeline of when it was taken |
| **Faces** | People named in Lightroom's, digiKam's or Windows' face regions are searchable; optional face scanning of photos and videos, run on this computer, groups lookalike faces to name, suggests faces of the people you name for you to confirm, marks where a person appears in a video, and keeps your decisions in a face database of their own |
| **Metadata** | Read/write XMP, IPTC, EXIF, ID3; add tags, ratings, location |
| **Organization** | Side-by-side comparison, and duplicate detection ("Presence") that recognizes a re-encoded, resized, or rotated copy as well as an identical one |
| **Related items** | Finds possible copies, the same film, album or series, and the closest capture times and places, each as its own group |
| **File operations** | Rename, Import (from folders, cards and drives, or a phone or camera on a cable) and Sync preview every file, and state how each name collision will be resolved, before they run |
| **Sync** | Bidirectional sync to NAS/network drives for backup and collaboration |
| **Editing** | Photos: resize, rotate, crop, perspective, temperature and tint, color adjustment with a live histogram, a before-and-after handle, and automatic color, straighten, and document correction. Videos and sound files: lossless trim, sound removal, rotation, and a re-muxed copy - in the file's own format or as an MP4 - that can repair a file other players will not play |
| **Movies** | Movie mixer joins photos, videos, sound files and screens of text into one MP4 with captions and crossfades, or into upright YouTube Shorts of up to three minutes |
| **Languages** | English plus 13 translation catalogs |

Don't need an index? [ImageWalker 3.0](https://imagewalker.com/) is Diffractor's minimal sibling: Diffractor's viewer,
player and editing tools for folders as they are, without indexing.

## Building

```bash
git clone https://github.com/ZacWalk/diffractor.git
```

The build uses CMake and requires Visual Studio with the C/C++ workload, Ninja, Python 3 and PowerShell 7. CMake
fetches the dependencies at the versions `cmake/dd-dependencies.json` pins, upstream [FFmpeg](https://github.com/FFmpeg/FFmpeg)
among them.
`dd.ps1` (Windows PowerShell 5.1 and 7+) and `./dd` (Linux/macOS POSIX `sh`) find the toolchain, configure with the
presets in `CMakePresets.json`, build with Ninja in `build/<preset>` and, on Windows, put the binaries in `exe/`
(`diffractor64.exe` and the unpackaged test program `diffractor64-tests.exe`).

```powershell
.\dd.ps1 debug                                           # Debug x64: exe\diffractor64-d.exe
.\dd.ps1 release                                         # Release x64: exe\diffractor64.exe
.\dd.ps1 test                                            # both builds; includes the MCP session test
.\dd.ps1 asan                                           # isolated Debug ASan CTest, including the unit suite
.\dd.ps1 asan-read C:\Photos --faces                      # ASan over a real collection, unable to change it
.\dd.ps1 asan-write                                     # ASan over the checks that write, on their own files
.\dd.ps1 test-release -L unit                            # the full unit suite and translation validator
.\dd.ps1 run                                             # build Release and launch it
.\dd.ps1 help                                            # list all build and packaging commands
python tools/dd.py build --config Release --arch x86     # the 32-bit desktop binary
python tools/dd.py build --winstore                      # the Store binary
.\dd.ps1 linux                                           # build the Linux binary in WSL and run it
.\dd.ps1 deb                                             # package the Linux Release as a .deb, in WSL
.\dd.ps1 vs                                              # open the folder in Visual Studio
```

Diffractor's own commands - packaging and releasing (`desktop`, `store`, `deploy`, `publish`), the Linux build,
`vs`, `cpu`, the version bumps and the rest - forward straight to `tools/diffractor.ps1` (`pwsh -File tools/diffractor.ps1`
lists them). `tools/dd.py` builds the 32-bit, Store and Linux binaries;
the x64 ones are dd's, packaging's included. Release packaging also requires NSIS, the Windows SDK and a
code-signing certificate, and fetches the 7-Zip it packs with.

[docs/testing.md](docs/testing.md) explains the test presets, including why the default Debug gate omits the slow unit suite;
[docs/product.md](docs/product.md) documents product behavior; [docs/design.md](docs/design.md) the
architecture, linking the subject documents; and [AGENTS.md](AGENTS.md) contributor routing and repository rules.

The sanitizer preset writes its intermediates to `build/asan`; its full unit suite can take
longer than ordinary Debug and has a two-hour timeout. Windows names its
binary `exe/diffractor64-asan-d.exe` so it can find the fixtures beside `exe/`
without overwriting the regular Debug program. `./dd asan` uses `build/linux-asan`
or `build/macos-asan`. GCC additionally enables UBSan: fatal in Diffractor's own code,
and reporting without stopping in the libraries it builds, whose fetched code can
reach undefined behaviour on corrupt input. macOS Clang uses ASan alone. Separately
configured external projects (including FFmpeg) are not instrumented by the CMake target
flags, though under the sanitizers FFmpeg's configure links the sanitizer runtime so its
probes of the instrumented libraries link; system libraries are not instrumented.

### The installer

[installer/diff.nsi](installer/diff.nsi), which `desktop` compiles into an installer for each build -
`diffractor-setup.exe` with the 64-bit program and `diffractor-setup-x86.exe` with the 32-bit one, each installing on
its own Windows alone - installs for the current user alone, into `%LOCALAPPDATA%\Diffractor`, beside the
collection's profile, face book and caches; uninstalling removes only what the installer wrote. `diffractor.zip` and
`diffractor-x86.zip` hold the same programs, and an update fetches the installer for the Windows Diffractor runs on.
A tick box puts Diffractor in Explorer's right-click menu for folders: ticked on a first install, kept as it was by an
update, and clearing it removes the entry.

| Switch | Effect |
|--------|--------|
| `/S` | Installs without a window or a shortcut, with the menu entry as last chosen, or as below |
| `/EXPLORERMENU=0`, `/EXPLORERMENU=1` | Leaves Diffractor out of Explorer's right-click menu, or puts it in |
| `/RR` | Starts Diffractor once installed |

### Icon artwork

`python tools\generate_icon.py` makes the desktop and installer ICOs, the installer's header and welcome pictures,
logo PNGs, macOS `.icns` and Linux artwork from the interlocking square geometry of `tools\logo.html`, with a
saturated palette; `--check` checks the committed bytes without writing, and `--output tmp\icon-128.png --size 128`
makes another size.
`python tools\generate_store_assets.py --output exe\Assets` makes the Store artwork from the same vectors, and also
accepts `--check`. Both need only Python 3.9+'s standard library and the self-contained `tools\iconlib.py`: no
fonts or Pillow.

## Command line

| Switch | Effect |
|--------|--------|
| `<file or folder>` | Opens it; a folder ending in `**` opens with its subfolders. A file goes to the running window unless [Options](docs/product.md#options) turns that off |
| `-new-window` | Opens a window of its own rather than reusing the running one |
| `-no-gpu` | Draws with the software renderer |
| `-no-indexing` | Leaves the collection unindexed |
| `-profile:<folder>` | Keeps settings, the index and map tiles in that folder rather than your own |
| `-collection:<folder>` | Makes one folder the whole collection; without `-profile`, its settings are kept in `<folder>-profile` |
| `-mcp`, `-mcp-ui:`, `-mcp-allow:` | Serves Diffractor's tools to an AI agent on stdin and stdout: see [docs/mcp.md](docs/mcp.md) |
| `-tool:<name> name=value ...` | Calls one of those tools once and prints its answer: see [docs/mcp.md](docs/mcp.md#10-a-single-call-from-the-command-line) |
| `/test[:<filter>]`, `-test-temp:<folder>` | Runs the test suite in `diffractor64-tests` (`diffractor-tests` on Linux), or the cases the filter names: see [docs/testing.md](docs/testing.md) |
| `-validate-po` | Checks the translations under `exe/languages` |

Paths are full paths; quote a switch or a `name=value` pair whose path has a space. A Movie project is a
plain-text `.dfv` file, one item per line in playing order, that a person or an agent can write
([format](docs/movie.md#6-project-files)); the `movie_check` and `movie_render` tools check and render projects
without opening a window ([docs/movie.md](docs/movie.md#9-checking-and-rendering-without-the-window)):

```powershell
.\exe\diffractor64.exe -tool:movie_render projects=D:\Projects output=D:\Movies 2>&1 | Out-Host
```

The `import_files` tool imports a folder - a camera's card, a phone's synced folder - as Import does, without a window,
copying only what no import has taken before, so Task Scheduler can run it every night. It uses the profile's Import
settings and exits with 1 when anything failed; [docs/mcp.md](docs/mcp.md#6-tasks) has the details:

```powershell
$program = "$env:LOCALAPPDATA\Diffractor\diffractor64.exe"
$import = '-tool:import_files "source=D:\Phone\Camera Roll" destination=\\nas\photos structure={year}_{month}_{day}'
Register-ScheduledTask -TaskName "Diffractor import" -Trigger (New-ScheduledTaskTrigger -Daily -At 2am) `
    -Action (New-ScheduledTaskAction -Execute $program -Argument $import)
```

## Contributing

Contributions are coordinated through [GitHub issues](https://github.com/ZacWalk/diffractor/issues).
Use [Poedit](https://poedit.net/) for catalogs under `exe/languages`, and run
`.\dd.ps1 test` before submitting a change.

## License

Diffractor's source code is licensed under the [Mozilla Public License 2.0](LICENSE), as are
[libdesktop](https://github.com/ZacWalk/libdesktop) and [libfiles](https://github.com/ZacWalk/libfiles),
which it is built on; [lib64](https://github.com/ZacWalk/lib64) and [libmug](https://github.com/ZacWalk/libmug)
are MIT. Anyone distributing a binary must tell its recipients where to get that source code, including
any changes made to it.

A released binary also includes libheif and libde265 (LGPL-3.0-or-later), FFmpeg (LGPL-2.1-or-later, configured
with `CONFIG_GPL 0` so that no GPL-only component is included) and the code libfiles ports from libexif and
libiptcdata (LGPL-2.1-or-later), as well as libaom and the libfacedetection and SFace weights, whose licences ask
for their text with a binary. Before distributing one, meet the obligations
[third-party](docs/third-party.md#licensing) lists: ship the licence texts in [licences](licences) beside it, let
its users relink it with modified versions of the LGPL libraries, and permit modification and reverse engineering
for that. Every other fetched library keeps its own licence and notices; the
[dependency inventory](docs/third-party.md#dependency-inventory) lists them all.
