# Linux

This document owns Diffractor on Linux: what runs, the platform boundary, what is unavailable, and how it builds and
installs. [Design](design.md#the-parts) owns the architecture and [product](product.md) the behaviour; libdesktop's
[platform](../../libdesktop/docs/platform.md) owns the services beneath both.

## Current support

Linux runs the whole application apart from what [Unavailable on Linux](#unavailable-on-linux) lists. It builds with
CMake and GCC and runs on libdesktop's SDL3 backend, on Wayland or X11, with Pango setting the text. Diffractor draws
its own title bar there as on Windows: the window has no frame of the system's, and SDL's hit test hands a drag or a
resize at its edges to the window system. Controls, menus and dialogs are libdesktop's views, and their icons the Fluent
UI System Icons font embedded in the binary ([third-party](third-party.md)), the same on both. The file and folder
pickers are the desktop's, which SDL shows through its portal or zenity; libdesktop offers them where `zenity --version`
answers, and elsewhere a picker does not open. Indexing, search, metadata, decoding, faces, collections, locations and
file operations share Windows' code and tests.

The software renderer draws every frame: the picture Windows shows with GPU use off
([rendering](rendering.md#backends)). On a hardware GPU, SDL_GPU presents what changed through Vulkan; a software
device - llvmpipe, lavapipe or SwiftShader - is refused, and SDL presents the frame without one.

What the desktop provides, Diffractor uses:

- **Sound** plays through SDL3's audio: PipeWire, PulseAudio or ALSA.
- **Movies** - Movie Render, and the recording of the window for an agent or a tutorial - are MP4 files of AV1 (libaom,
  in real-time mode) and AAC, written by Diffractor's own FFmpeg build ([av_movie_writer.c](../src/av_movie_writer.c)).
  A recording is made from the window's own pixels.
- **The network** is libcurl's: map tiles, crash reports and the Support report.
- **Delete** moves items to the desktop's Trash; where a drive has none, Diffractor says so and deletes permanently only
  once the user agrees ([product](product.md#metadata-editing-and-files)).
- **The clipboard** carries files in the forms the file managers use (`x-special/gnome-copied-files`,
  `x-special/mate-copied-files`, `text/uri-list` and `application/x-kde-cutselection`), text as UTF-8, and pictures as
  PNG and BMP. Files dropped on the window arrive through SDL.
- **Import** lists mounted drives and cards, and phones and cameras connected over MTP (libmtp).
- **Links, files and folders** open in the desktop's handler, through `xdg-open`. Show in file browser opens the item's
  folder, with nothing selected.
- **A second launch** hands its files to the running window, as on Windows.
- **Switches** take `-` or `--`: a leading `/` starts a path.

**Tests.** `diffractor.unit` runs the embedded suite under SDL's offscreen driver, in Debug and Release.
`diffractor.agent` runs an agent session, as on every platform, and `diffractor.agent-session` runs
[test_mcp_session.py](../tools/test_mcp_session.py) on X11 under `xvfb-run`; CMake registers it where xvfb-run, xauth
and Python 3 are installed, and warns where they are not. A test that only a Release build runs skips in Debug through
`df_debug_build()`. Without a display, an agent session starts on SDL's offscreen driver: its windows are laid out,
drawn and hit as shown ones are, and a menu or popup is a window of its own. [Testing](testing.md#taxonomy) owns the
suite.

### Desktop icon

The window carries the embedded `app-icon.bmp`, which SDL sets with `_NET_WM_ICON` on X11, and with
`xdg_toplevel_icon_v1` on a Wayland compositor that has it. Desktops find the launcher, and its icon, by the application
ID `com.diffractor.Diffractor`, which `df_app_config` in [app.c](../src/app.c) gives SDL and which names the `.desktop`
file.

CMake writes a launcher for the build, `com.diffractor.Diffractor.desktop` in the build directory, naming that build's
binary and `src/Res/app.png` by path. Copy it to `$XDG_DATA_HOME/applications/` (normally
`~/.local/share/applications/`), keeping its name, for the desktop to list the build. A package installs its own
([Install](#install)).

### Crashes

A fatal signal writes a report into the data folder, then ends the process as the system's default would. The next start
deals with the report as it deals with a Windows run's, and skips the files the crash had open
([design](design.md#crash-loop-protection)). [crash.md](crash.md#8-linux-reports) owns the report and how to resolve
one: against the Debian package's `.debug` file ([Debian package](#debian-package)), or the Flatpak's `.Debug` extension
([packaging](../packaging/flatpak/README.md)). A Debug build's `debug_action` tool crashes on purpose, and
`kill -SEGV <pid>` signals any build ([attribution](crash.md#7-attribution)).

## Platform boundary

Portable code reaches the operating system through libdesktop -
[platform.h](../../libdesktop/include/libdesktop/platform.h) for its services,
[draw.h](../../libdesktop/include/libdesktop/draw.h) and [ui.h](../../libdesktop/include/libdesktop/ui.h) for the window
layer - and through Diffractor's own `platform_*` files. The entry point is the same on both: `main` in
[main.c](../src/main.c) calls `df_app_config` in [app.c](../src/app.c), then `pf_run`. Portable code expresses the
operation it intends rather than the shape of a Win32 call.

- **Lint keeps the boundary.** `platform-containment` in [lint_repo.ps1](../tools/lint_repo.ps1) rejects a Windows
  header, or `HWND`, `LRESULT`, `WPARAM` or `LPARAM`, outside `platform.h`, the `platform_*` files, the platform tests
  and the Windows test runner. Only `platform_win_av.c`, `platform_win_media_shell.c`, `platform_win_movie_writer.c`,
  `platform_win_portable_devices.c`, `platform_win_record.c`, `test_platform_win.c` and `test_runner_win.c` use one.
- **Linux builds its own files in their place.** [platform_linux_app.c](../src/platform_linux_app.c) answers that there
  is no hardware video decode, makes the movie writer and records the window;
  [platform_linux_media_shell.c](../src/platform_linux_media_shell.c) stands in for the Windows shell's services; and
  [platform_linux_mtp.c](../src/platform_linux_mtp.c), with
  [platform_linux_mtp_libmtp.c](../src/platform_linux_mtp_libmtp.c), reaches phones and cameras.
  [test_runner_linux.c](../tests/test_runner_linux.c) registers the Linux platform tests,
  [test_platform_linux.c](../tests/test_platform_linux.c) and
  [test_platform_linux_mtp.c](../tests/test_platform_linux_mtp.c).
- **A stand-in never reports success** for a user-visible operation it did not perform: it answers that the service is
  unavailable, and the command that needs it stays out of the interface.

## Unavailable on Linux

A service libdesktop's Linux backend does not offer answers as unavailable, and a capability that answers false keeps
its command out of the interface; libdesktop's [platform](../../libdesktop/docs/platform.md) lists its own. In
Diffractor, Linux has no:

- Print, Burn, Desktop background, Share, Email, Eject, Properties or Scan, each of which
  [app_commands.c](../src/app_commands.c) leaves out of the interface;
- choice of program to open an item with: Open with lists Diffractor's own tools;
- shell properties or thumbnails, which on Windows describe a file whose content is offline, such as a cloud drive's
  placeholder;
- hardware video decode;
- dragging items out to another program: SDL starts no drag;
- spell checking;
- update check or installer: a Linux build compiles [app_build_package.c](../src/app_build_package.c), and the package
  manager updates it ([design](design.md#settings-and-the-network)).

## Build

CMake is the only build description ([One build description](#one-build-description)). On Linux it builds with GCC, and
the system supplies the window layer's libraries, Pango, libcurl, the audio backends' development packages and libmtp:
[linux.yml](../.github/workflows/linux.yml) names the packages, and `python3 tools/dd.py setup` installs the same list.
Everything else is as on Windows: the pinned dependencies, and libdesktop, libfiles, lib64 and libmug at their pins or
from sibling checkouts ([dependencies](../../dd/docs/build.md#dependencies)).

`./dd` builds the `linux-debug` and `linux-release` presets of [CMakePresets.json](../CMakePresets.json) into
`build/<preset>`, as `.\dd.ps1` builds Windows ([the wrappers](../../dd/docs/build.md#the-wrappers)): `./dd build`,
`./dd test`, `./dd asan`, which builds and tests the `linux-asan` preset, and `./dd run`, which builds Release and
starts it. `./dd setup`, `./dd info` and `./dd deb` run [tools/dd.py](../tools/dd.py), which also builds on its own:

```bash
python3 tools/dd.py setup    # install the packages the build needs, with sudo; --check only reports
python3 tools/dd.py build    # Debug; --config Release for the other
python3 tools/dd.py test     # the build's diffractor.* tests, as CI runs them; with names, the tests they match
python3 tools/dd.py run      # start the build
python3 tools/dd.py linux    # build Release and start it
python3 tools/dd.py deb      # a Debian package of the Release build (Debian package, below)
python3 tools/dd.py info     # the build directory, the binary and the tools found
```

tools/dd.py builds into `tmp/linux-build/`, or - for a checkout on a Windows drive under WSL, where a tree is slow and
FetchContent cannot rename the folders it extracts - into `~/.cache/diffractor/<checkout path>/linux-build`
(`$XDG_CACHE_HOME` where set). CI's [linux.yml](../.github/workflows/linux.yml) builds and tests Release with it on
Ubuntu 24.04 x64, and compares the two FFmpeg configurations with
[compare_ffmpeg_config.py](../tools/compare_ffmpeg_config.py). Debug, `./dd asan` and ARM64 are checked by hand.

From Windows, `.\dd.ps1 linux` builds Release in WSL and starts it on WSLg's display; `--config Debug` builds the other,
and the remaining arguments pass to Diffractor. It stops first if a package the build needs is missing -
`python3 tools/dd.py setup` inside WSL installs them - or if there is no display. `.\dd.ps1 deb` builds the Debian
package in WSL.

- **FFmpeg** builds from its upstream archive through its own configure and make
  ([FFmpeg.cmake](../../libfiles/cmake/media/FFmpeg.cmake)), with libfiles' libaom and FFmpeg's AAC encoder for the movie writer;
  Windows compiles it from the configuration kept in [ffmpeg-windows](../../libfiles/cmake/media/ffmpeg-windows).
- **JPEG**: libdesktop's Linux JPEG loader uses libfiles' static libjpeg-turbo (`LIBDESKTOP_JPEG_TARGET` is
  `libfiles::jpeg` in [DiffractorLibdesktop.cmake](../cmake/DiffractorLibdesktop.cmake)), so no system libjpeg is
  linked.
- **The executable exports none of its static libraries' symbols.** It links libpng, zlib, bzip2 and Brotli, and the
  FreeType, libcurl and GLib it loads name the same functions, so GNU ld would export Diffractor's copies for them to
  bind to - and libdecor's GTK plugin, which brings GTK's libpng, is refused while `png_free` is defined twice. The link
  passes `--exclude-libs,ALL` ([DiffractorCompilerPolicy.cmake](../cmake/DiffractorCompilerPolicy.cmake)), and a Linux
  platform test reads the binary's own dynamic symbol table to keep it so.
- **The runtime files**: the binary stays in the build directory, with the test fixtures, the language catalogs and the
  location data linked beside it ([CMakeLists.txt](../CMakeLists.txt)).

### One build description

Repository lint rejects tracked `.sln`, `.vcxproj` and `.vcxproj.filters` files, so no second build description can
drift from CMake. A fetched dependency's own build system never builds the application; Diffractor's CMake modules
decide how each joins the build, FFmpeg's configure and make on Linux among them.

## Install

`cmake --install`, on Linux alone ([DiffractorLinuxInstall.cmake](../cmake/DiffractorLinuxInstall.cmake)), lays out:

| Path | Holds |
|---|---|
| `lib/diffractor/` | The binary, `languages/`, `dictionaries/` and `location-{countries,places,states}.txt` |
| `bin/diffractor` | A relative link to the binary |
| `share/applications/com.diffractor.Diffractor.desktop` | The launcher |
| `share/metainfo/com.diffractor.Diffractor.metainfo.xml` | The AppStream description a software centre shows |
| `share/icons/hicolor/<n>x<n>/apps/com.diffractor.Diffractor.png` | The icon at 64, 128, 256 and 512 pixels |
| `share/licenses/com.diffractor.Diffractor/` | Eight licence texts: Diffractor's, and those of what it is built from |

The licence texts are Diffractor's, the LGPL and GPL texts of the libraries it links, and libaom's, libfacedetection's
and SFace's ([third-party](third-party.md)). Diffractor finds its language catalogs and location data in the folder of
the running binary, which it reads from `/proc/self/exe`; the kernel answers that with the link's target, so
`bin/diffractor` leads it to `lib/diffractor/`. The location data may also be in the data folder.
[generate_icon.py](../tools/generate_icon.py) draws the 64-, 128- and 256-pixel icons, and its `--check` keeps them
current; the 512-pixel one is `src/Res/app.png`.

### Debian package

`python3 tools/dd.py deb` - `./dd deb`, or `.\dd.ps1 deb` from Windows, which builds in WSL - builds Release and
packages what `cmake --install --prefix /usr` lays out as one `diffractor_<version>_<arch>.deb` in the repository root.
Its version is the one the application reports, the release and build in [app_version.c](../src/app_version.c). It needs
dpkg-dev, which build-essential installs. The package is built where CI builds, on Ubuntu 24.04; a distribution without
apt uses the [Flatpak](#flatpak). `sudo apt install ./diffractor_<version>_<arch>.deb` installs it with what it depends
on, and `sudo apt remove diffractor` removes it.

- **Dependencies** are the libraries dpkg-shlibdeps finds the binary linked against, and those it loads while it runs,
  which [tools/dd.py](../tools/dd.py) names: SDL's X11, Wayland, EGL, OpenGL and ALSA backends and the X screen saver
  extension are dependencies, and its PulseAudio, PipeWire, libdecor, D-Bus and XTest ones recommendations, each only
  where the binary names it. JPEG decoding uses libfiles' static libjpeg-turbo, so the package depends on no system
  libjpeg.
- **Debug information**: the packaged binary keeps its symbol table but not the debug information the vendored libraries
  are built with, which goes to `diffractor_<version>_<arch>.debug` beside the package; the binary's debug link names it
  ([crash](crash.md#8-linux-reports)).

### Flatpak

[packaging/flatpak](../packaging/flatpak/README.md) builds `com.diffractor.Diffractor` on `org.freedesktop.Platform`
26.08 from the sibling checkouts - libdesktop, libfiles, lib64 and libmug - with libmtp its one other module, on the
runtime's libusb; its README has the commands. Its permissions:

- `--share=ipc`, `--socket=wayland` and `--socket=fallback-x11`: the window;
- `--socket=pulseaudio`: sound;
- `--share=network`: map tiles, and crash and Support reports;
- `--filesystem=host`: the user's whole collection, removable drives included, and the host Trash Delete uses;
- `--device=all`: phones and cameras over USB (MTP).

Settings, the log (`diffractor.log`, and the run before as `diffractor.previous.log`), crash reports, the index, the
people database and the map tiles are in `~/.var/app/com.diffractor.Diffractor/data/diffractor/`. Outside a Flatpak they
are in `$XDG_DATA_HOME/diffractor` (`~/.local/share/diffractor` by default) or the `-profile:` folder, except that a
binary in a folder it can write - a build directory - keeps its log beside itself. The instance lock, and the socket a
second launch hands its files through, are in `$XDG_RUNTIME_DIR`.

## Where this lives

- [platform_linux_app.c](../src/platform_linux_app.c),
  [platform_linux_media_shell.c](../src/platform_linux_media_shell.c),
  [platform_linux_mtp.c](../src/platform_linux_mtp.c) and
  [platform_linux_mtp_libmtp.c](../src/platform_linux_mtp_libmtp.c): Diffractor's Linux files.
- [av_movie_writer.c](../src/av_movie_writer.c): movies written with FFmpeg's own encoders.
- [app_commands.c](../src/app_commands.c): the commands a platform shows.
- [test_runner_linux.c](../tests/test_runner_linux.c), [test_platform_linux.c](../tests/test_platform_linux.c) and
  [test_platform_linux_mtp.c](../tests/test_platform_linux_mtp.c): the Linux platform tests.
- libdesktop's [platform.h](../../libdesktop/include/libdesktop/platform.h),
  [draw.h](../../libdesktop/include/libdesktop/draw.h) and [ui.h](../../libdesktop/include/libdesktop/ui.h): what
  portable code calls.
- libdesktop's [sdl_core.c](../../libdesktop/src/platform/sdl/sdl_core.c) and
  [sdl_window.c](../../libdesktop/src/platform/sdl/sdl_window.c): the start, the headless driver, windows, popups and
  the icon; [sdl_gpu.c](../../libdesktop/src/platform/sdl/sdl_gpu.c) and
  [sdl_present.c](../../libdesktop/src/platform/sdl/sdl_present.c): presentation;
  [dialogs_sdl.c](../../libdesktop/src/platform/sdl/dialogs_sdl.c),
  [clipboard_sdl.c](../../libdesktop/src/platform/sdl/clipboard_sdl.c) and
  [drag_sdl.c](../../libdesktop/src/platform/sdl/drag_sdl.c): the pickers, the clipboard and drops;
  [os_linux.c](../../libdesktop/src/platform/linux/os_linux.c): what the SDL backend asks of Linux, spelling's absence
  among it; [text_pango.c](../../libdesktop/src/draw/pango/text_pango.c): text.
- libdesktop's [trash_linux.c](../../libdesktop/src/sys/linux/trash_linux.c),
  [volume_linux.c](../../libdesktop/src/sys/linux/volume_linux.c) and
  [seams_linux.c](../../libdesktop/src/sys/linux/seams_linux.c): the Trash, drives and the running binary's path;
  [launch_posix.c](../../libdesktop/src/sys/app/posix/launch_posix.c),
  [seams_linux.c](../../libdesktop/src/sys/app/linux/seams_linux.c),
  [instance_posix.c](../../libdesktop/src/sys/app/posix/instance_posix.c) and
  [crash_posix.c](../../libdesktop/src/sys/app/posix/crash_posix.c): opening, revealing, a second launch and crash
  reports; [web_libcurl.c](../../libdesktop/src/web/web_libcurl.c): the network.
- [CMakeLists.txt](../CMakeLists.txt) and [DiffractorCompilerPolicy.cmake](../cmake/DiffractorCompilerPolicy.cmake): the
  Linux sources, the runtime links and the export rule;
  [DiffractorLinuxInstall.cmake](../cmake/DiffractorLinuxInstall.cmake): the launcher and the install rules;
  [FFmpeg.cmake](../../libfiles/cmake/media/FFmpeg.cmake) and [compare_ffmpeg_config.py](../tools/compare_ffmpeg_config.py):
  FFmpeg's configure, and its check against Windows'.
- [packaging/linux](../packaging/linux/com.diffractor.Diffractor.desktop.in): the launcher template, the AppStream
  metadata and the icons; [com.diffractor.Diffractor.yml](../packaging/flatpak/com.diffractor.Diffractor.yml): the
  Flatpak manifest.
- [tools/dd.py](../tools/dd.py), run by [dd](../dd), and from Windows by [diffractor.ps1](../tools/diffractor.ps1): the
  Linux build, `setup`, `linux`, `test`, `deb` and the build directory.
- [linux.yml](../.github/workflows/linux.yml): the build and suite CI runs; `platform-containment` and
  `one-build-description` in [lint_repo.ps1](../tools/lint_repo.ps1): the boundary's lint.
