---
description: The platform boundary - what may live here, and what must not leak out.
applyTo: 'src/platform*.cpp, src/platform*.h'
---

# The platform boundary

Owning documents: [implementation](../../docs/implementation.md) for the boundary, [Linux port](../../docs/linux.md)
for what Linux supports.

## This is the only place system code exists

System headers, Windows API calls and OS handle types (`HWND`, `LRESULT`, `WPARAM`, `LPARAM`, `<windows.h>`,
`d3d11`, `dxgi`, `dwrite`, `shlobj`, `shellapi`, `wincodec`) appear **only** in `platform*` files, apart from the
entry points in `app.cpp`; the lint enforces this. `test_platform_win.cpp` is the single test file permitted Windows
system headers, which keeps every other test file free of them; `test_platform_linux.cpp` is its Linux counterpart,
testing what only Linux builds.

## Adding to the abstraction

When portable code needs a system capability, add it to libdesktop's
[libdesktop/platform.h](https://github.com/ZacWalk/libdesktop/blob/main/include/libdesktop/platform.h) - a change
made in libdesktop, under its own AGENTS.md - as an intention the Linux side can implement honestly, not a thin
wrapper over one API: a function named for a Win32 call has leaked the boundary even though it compiles. A service
only the window layer can implement is declared in libdesktop's
[render.h](https://github.com/ZacWalk/libdesktop/blob/main/include/libdesktop/render.h) or
[ui.h](https://github.com/ZacWalk/libdesktop/blob/main/include/libdesktop/ui.h) instead, and implemented by its
render backends (`src/render/win`, `src/render/linux`). What stays here is the application's own: its side of
FFmpeg's hardware decoding (`platform_win_av.cpp`); which writer writes a movie - the system's on Windows, FFmpeg's
own on Linux - behind `df::create_movie_writer` (`av_movie_writer.h`); the screen recorder
(`platform_win_record.cpp`); Diffractor's media/device shell services (portable devices/MTP/WIA import, disc
burning, desktop wallpaper and photo-manager shell actions in `platform_media_shell.h`,
`platform_win_media_shell.cpp`, `platform_win_portable_devices.cpp`, `platform_linux_media_shell.cpp` and
`platform_linux_mtp*.cpp`); its resource script; and its Linux glue (`platform_linux_app.cpp`). `src/app.cpp` owns
`main`, the same on both systems, which calls `platform::run`.

Every new platform capability needs a Linux implementation or an explicit unavailable answer. libdesktop's
[Linux backend](https://github.com/ZacWalk/libdesktop/blob/main/docs/platform.md#the-backends-linux-builds) lists what it
answers as unavailable, and [linux.md](../../docs/linux.md) what that removes from Diffractor.
`platform_linux_app.cpp` supplies the Linux hardware-decode, movie-writer and screen-recorder answers and registers
the Linux platform tests, `test_platform_linux.cpp`; it is built instead of the Windows-only `platform_win_av.cpp`,
`platform_win_record.cpp` and `test_platform_win.cpp`.

## Capability is answered at run time

A command the platform cannot perform is **absent, not dimmed**, and that is asked of the running system, not fixed
at build time, so the same build offers a command on one machine and not another. `can_recycle` is the model: it
asks about the path in front of it.

## Checks

On Windows, `.\dd.ps1 build debug`, `.\exe\diffractor64-d.exe /test:*path* | Out-Host`, then `.\dd.ps1 test`. On
Linux or in WSL, `python3 tools/dd.py build` then `python3 tools/dd.py test`, as `.github/workflows/linux.yml` runs
them. A new `platform::` capability without a Linux counterpart breaks the Linux build, not the Windows one, so say
so in the summary when you could not run it.
