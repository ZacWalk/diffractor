# Linux Port

This document owns Diffractor's Linux support: what runs, the platform boundary, what is unavailable,
and how it builds and installs. [Implementation](implementation.md) owns architecture and
[Design](design.md) user behavior; libdesktop's
[Linux backend](https://github.com/ZacWalk/libdesktop/blob/main/docs/platform.md#the-linux-backend)
owns the platform services beneath it.

## Current Support

Linux runs the whole application apart from what [Unavailable On Linux](#unavailable-on-linux) lists.
It builds with CMake and GCC and runs on libdesktop's Linux window layer: SDL3 windows on Wayland or X11,
drawn by the software renderer into one buffer the size of the window and presented once a frame, with
Pango setting the text. The title bar, view and status bar are regions of that one window rather than
windows of their own. Frames, controls, menus, dialogs and the file and folder pickers are the ones
Windows shows, since libdesktop draws them itself on both platforms, and the picture keeps the software
renderer's contract ([rendering](rendering.md#backends)). Indexing, search, metadata, image and media
decode, face search, collections, locations and file operations share Windows' model and tests.

What the desktop provides, Diffractor uses:

- **Sound** plays through SDL3's audio: PipeWire, PulseAudio or ALSA.
- **Movies** - Movie Render, and the recording of the window for an agent or a tutorial - are MP4 files
  of AV1 (libaom, in real-time mode) and AAC, written by Diffractor's own FFmpeg build
  ([av_movie_writer.cpp](../src/av_movie_writer.cpp)), since the system has no encoder to ask.
- **The network** is libcurl's: map tiles, spelling dictionaries, and crash and Support reports.
- **Delete** moves items to the desktop's Trash. Where a drive has none - a network share, a Windows
  drive under WSL, a memory file system - Diffractor says so and deletes permanently only once the user
  agrees, as on Windows when the Recycle Bin cannot take something.
- **The clipboard** carries files, pictures and text in the forms the file managers use - Nautilus, Dolphin,
  Nemo, Caja and Thunar's. Files dropped on the window arrive as on Windows.
- **Import** lists mounted drives and cards, and phones and cameras connected over MTP (libmtp).
- **Links, files and folders** open in the desktop's handler (`xdg-open`); Open in file browser opens
  the item's folder, with nothing selected.
- **A second launch** hands its files to the running window, as on Windows.

The embedded suite runs headless in Debug and Release; `_DEBUG` is an MSVC definition, so Linux runs the
Release-only tests (`#ifndef _DEBUG`) in both. A Linux Debug build defines `_GLIBCXX_ASSERTIONS`, so the
suite checks the standard library's preconditions - an index past the end, a clamp whose bounds have
crossed - as MSVC's Debug library does, and as the Flatpak, built with the SDK's flags, checks them where
a slip ends the process. An agent session's window, and its menus and dialogs, are
never shown on a display, yet are laid out, drawn and hit as a shown window is, and the agent-session
checks in [testing](testing.md) run on Linux as on Windows. Without a display - or under SDL's offscreen
video driver - a session gets SDL's offscreen windows, which have no popups: its menus do not open.

### Desktop icon

On X11 the window carries the embedded `app-icon.bmp`. Wayland and X11 desktops find the launcher and
icon through the application ID, `com.diffractor.Diffractor`, which [app.cpp](../src/app.cpp) sets with
`core::set_app_id` and which names the `.desktop` file; X11's `WM_CLASS` class carries it too. CMake
writes a `com.diffractor.Diffractor.desktop` launcher into the build directory, naming that build's
binary and `src/Res/app.png` by path. Copy it to
`$XDG_DATA_HOME/applications/com.diffractor.Diffractor.desktop` (normally `~/.local/share/applications/`),
keeping its file name and the checkout's paths. It is a launcher for a local build; a package installs its
own ([Install](#install)).

### Crashes

A Linux run that dies of a fatal signal ends with it, as the system's default would, after libdesktop's
handler has written a report into `$XDG_DATA_HOME/diffractor`. The next start adds the files the faulting
thread had open to the skip list before anything scans, and sends the report as Windows sends a crash -
the same setting and exclusions, from the web queue. [crash.md](crash.md#8-linux-reports) owns what a
report holds and how to resolve one. A Release build from source compiles Diffractor's own code without
`-g`, so a report resolves to function names from the binary's symbol table, and to source lines only
against debug information of the same build. The Debian package keeps that information in a `.debug` file
beside it ([Debian package](#debian-package)), and the Flatpak is compiled with it and keeps it in its
`.Debug` extension ([packaging](../packaging/flatpak/README.md)). `debug_action`'s `crash` and `send-crash-report`
are compiled under MSVC's `_DEBUG`, which GCC never defines, so a Linux build has neither: signal the
process instead.

## Platform Boundary

Portable code depends on libdesktop's
[platform.h](https://github.com/ZacWalk/libdesktop/blob/main/include/libdesktop/platform.h) for
operating-system services, and on its
[render.h](https://github.com/ZacWalk/libdesktop/blob/main/include/libdesktop/render.h) and
[ui.h](https://github.com/ZacWalk/libdesktop/blob/main/include/libdesktop/ui.h) for the window layer.
Operating-system headers, handles and system calls stay in libdesktop and Diffractor's own `platform*`
files; the entry point, `main` in [app.cpp](../src/app.cpp), is the same on both and calls
`platform::run`. Repository lint enforces what source text shows of this boundary and allows OS headers in
any `platform*` file; only `platform_win_av.cpp`, the screen recorder `platform_win_record.cpp` and the
Windows platform tests use them. [platform_linux_app.cpp](../src/platform_linux_app.cpp) is built in their
place: it answers that there is no hardware video decode, makes the movie writer, records the window from
its own pixels, and registers the Linux platform tests,
[test_platform_linux.cpp](../src/test_platform_linux.cpp).

Portable code expresses the intended operation rather than mirroring a Win32 API shape. A Linux stand-in
may support headless tests, but never reports success for a user-visible operation it did not perform.

Path identity follows the filesystem: case-insensitive on Windows, case-sensitive on Linux. Case-folded
comparison suits media types, tags and other vocabulary, not path-keyed containers; a Linux drive is named
by its mount point, so the drive a folder is on is the one whose path holds it. Property ratios and search
terms are read with `_snscanf_s` (in `model_property.cpp` and `model_search.cpp`), which libdesktop shims
on Linux and which can read damaged text differently there; dates, and the numbers in a photo's metadata,
parse by one rule on both platforms - libdesktop's and libfiles'.

## Unavailable On Linux

A service libdesktop's Linux backend does not implement answers as unavailable, and a capability query
that answers false keeps its command out of the interface; libdesktop's
[list](https://github.com/ZacWalk/libdesktop/blob/main/docs/platform.md#the-linux-backend) is the complete
one. In Diffractor that means no:

- GPU backend or hardware video decode;
- dragging items out to another program - SDL cannot start a drag;
- Print, Desktop background, Properties, Scan, Share or Email, Burn or Eject - each is absent from the
  interface;
- opening an item with a program of the user's choosing: Open with lists Diffractor's own tools;
- Windows Shell features such as associations, Explorer thumbnails and taskbar progress;
- update check or installer: a Flatpak is updated by Flatpak and a build from source by its checkout, so
  every Linux build compiles them out ([implementation](implementation.md)).

## Build

CMake is the only build description. Linux builds the same fetched dependencies, upstream FFmpeg through
its own configure and make - with libfiles' libaom and FFmpeg's AAC encoder for the movie writer - and
libfiles, libdesktop, lib64 and libmug at their pins, or sibling `../libfiles`, `../libdesktop`,
`../lib64` and `../libmug` checkouts. The system supplies the window layer's libraries, libcurl, libjpeg-turbo,
the audio backends' development packages and libmtp. The binary stays in the build directory, with the runtime
fixtures, catalogs, dictionaries and location data linked beside it.

The executable exports none of its static libraries' symbols. It links libpng, zlib, bzip2 and Brotli, and
the FreeType, libcurl and GLib it loads name the same functions, so GNU ld would export Diffractor's copies
for them to bind to - and libdecor's GTK plugin, which brings GTK's libpng, is refused while `png_free` is
defined twice. The link passes `--exclude-libs,ALL`, and a Linux platform test reads the binary's own
dynamic symbol table to keep it so.

```bash
bash ./dd setup    # install the packages the build needs; uses sudo
bash ./dd build    # Debug; --config Release for the other
bash ./dd test     # the embedded suite, as CI runs it
bash ./dd run
bash ./dd deb      # a Debian package of the Release build (Install, below)
```

`./dd` runs `dd.ps1` under PowerShell, or `tools/dd.py` without it; it is checked in without an
executable bit, hence `bash`. The build goes to `tmp/linux-build/`, or - for a checkout on a Windows drive,
where a tree is slow and FetchContent cannot rename the directories it extracts - to
`~/.cache/diffractor/<checkout path>/linux-build` (`$XDG_CACHE_HOME` where set); `./dd info` names it. A
leading `/` starts a path on Linux, so switches take `-` or `--` there.
[linux.yml](../.github/workflows/linux.yml) is authoritative for the compiler and packages, and
`./dd setup` installs the same list.

From Windows, `.\dd.ps1 linux` builds Release in WSL and starts it on WSLg's display (`--config Debug`
builds the other; further arguments reach Diffractor). It stops first if a package the build needs is
missing - `./dd setup` inside WSL installs them - or if there is no display. FFmpeg arrives as an
upstream archive, so a Windows checkout's CRLF line endings never reach its `configure`.

### One build description

Repository lint rejects tracked `.sln`, `.vcxproj` and `.vcxproj.filters` files, so no second build
description can drift from CMake. A fetched dependency's own build system never builds the application;
Diffractor's CMake modules decide how each joins the build, FFmpeg's configure and make on Linux among
them.

## Install

`cmake --install` (Linux only) lays out `lib/diffractor/` - the binary, `languages/`, `dictionaries/` and
`location-*.txt`, which Diffractor reads from the folder of the running binary - `bin/diffractor` (a
relative link to it), `share/applications/com.diffractor.Diffractor.desktop`,
`share/metainfo/com.diffractor.Diffractor.metainfo.xml`,
`share/icons/hicolor/{64,128,256,512}/apps/com.diffractor.Diffractor.png` and
`share/licenses/com.diffractor.Diffractor/`.

### Debian package

`./dd deb` - `.\dd.ps1 deb` from Windows, which builds in WSL - builds Release and packages what
`cmake --install --prefix /usr` lays out as `diffractor_<version>_<architecture>.deb` in the repository
root, with the version the application reports. It installs on the release it was built on and later ones:
built on Ubuntu 24.04, the floor CI builds on, it serves Ubuntu 24.04 and later, while Debian names some of
its libraries otherwise. `sudo apt install ./diffractor_<version>_amd64.deb` installs it, with what it
depends on, and `sudo apt remove diffractor` removes it.

- Its dependencies are the libraries dpkg-shlibdeps finds the binary linked against, and those it loads
  while it runs, which [tools/dd.py](../tools/dd.py) names: SDL's X11, Wayland, EGL and ALSA backends and
  libjpeg-turbo are dependencies, its PulseAudio, PipeWire, libdecor, D-Bus and XTest ones recommendations.
- The packaged binary keeps its symbol table but none of the debug information vendored libraries are built
  with: that goes to `diffractor_<version>_<architecture>.debug` beside the package, which shares the
  binary's build id and resolves a tester's crash report to source lines.

### Flatpak

[packaging/flatpak](../packaging/flatpak) builds `com.diffractor.Diffractor` on
`org.freedesktop.Platform//26.08` from the sibling checkouts, with libmtp as its only module - libusb is the
runtime's; its README has the commands. Its permissions:

- `--share=ipc`, `--socket=wayland` and `--socket=fallback-x11`: the window;
- `--socket=pulseaudio`: sound;
- `--share=network`: map tiles, spelling dictionaries and crash and Support reports;
- `--filesystem=host`: the user's whole collection, removable drives included, and the host Trash that
  Delete uses;
- `--device=all`: phones and cameras over USB (MTP).

Settings, the log (`diffractor.log`, and the run before as `diffractor.previous.log`), crash reports and the
people database are in `~/.var/app/com.diffractor.Diffractor/data/diffractor/`, and the index and map tiles
in `~/.var/app/com.diffractor.Diffractor/cache/diffractor/`; the instance lock files are in
`$XDG_RUNTIME_DIR/app/com.diffractor.Diffractor/`. Outside a Flatpak the same files are in
`$XDG_DATA_HOME/diffractor` and `$XDG_CACHE_HOME/diffractor`, except that a binary in a folder it can write -
a build directory - keeps its log beside itself.

## Where this lives

- libdesktop's [platform.h](https://github.com/ZacWalk/libdesktop/blob/main/include/libdesktop/platform.h)
  and [render.h](https://github.com/ZacWalk/libdesktop/blob/main/include/libdesktop/render.h): the
  abstraction required from each platform.
- libdesktop's [SDL](https://github.com/ZacWalk/libdesktop/tree/main/src/platform/sdl),
  [POSIX](https://github.com/ZacWalk/libdesktop/tree/main/src/platform/posix) and
  [Linux](https://github.com/ZacWalk/libdesktop/tree/main/src/platform/linux) backends, its
  [SDL window layer](https://github.com/ZacWalk/libdesktop/blob/main/src/render/sdl/window_device.cpp)
  and [Pango text](https://github.com/ZacWalk/libdesktop/blob/main/src/render/pango/text.cpp), and
  [platform_linux_app.cpp](../src/platform_linux_app.cpp): the Linux implementation.
- [av_movie_writer.cpp](../src/av_movie_writer.cpp): movies written with FFmpeg's own encoders.
- [app_crash_report.cpp](../src/app_crash_report.cpp) and libdesktop's
  [posix/crash.cpp](https://github.com/ZacWalk/libdesktop/blob/main/src/platform/posix/crash.cpp) and
  [linux/crash.cpp](https://github.com/ZacWalk/libdesktop/blob/main/src/platform/linux/crash.cpp): the Linux
  crash report.
- [test_platform_linux.cpp](../src/test_platform_linux.cpp): the Linux platform tests.
- libdesktop's [dialect.h](https://github.com/ZacWalk/libdesktop/blob/main/include/libdesktop/core/dialect.h):
  cross-platform compatibility helpers, `_snscanf_s` among them.
- [CMakeLists.txt](../CMakeLists.txt) and the `cmake/` modules: the build description, the Linux sources,
  the runtime links, the `.desktop` launcher and the install rules
  ([DiffractorLinuxInstall.cmake](../cmake/DiffractorLinuxInstall.cmake)).
- [packaging/](../packaging): the launcher template, metadata, icons and the Flatpak manifest.
- [dd](../dd), [dd.ps1](../dd.ps1) and [tools/dd.py](../tools/dd.py): the drivers - `setup`, `linux`, `deb` and
  the build directory.
- [linux.yml](../.github/workflows/linux.yml): the Debug and Release builds and suites CI runs.
