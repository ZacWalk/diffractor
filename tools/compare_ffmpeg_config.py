#!/usr/bin/env python3
# This file is part of the Diffractor photo and video organizer
# Copyright 2026  Zac Walker
#
# Purpose: Compare the two FFmpeg configurations against each other. FFmpeg is configured twice and
# nothing keeps the two answers in step: Windows compiles from config-x64.h, kept in
# libfiles' cmake/media/ffmpeg-windows because configure needs a shell, while Linux runs FFmpeg's own
# configure. A format can therefore be supported on one platform and silently absent on the other,
# and no build failure, test or diff reveals it.
#
# This has already found four divergences, each silent: zlib declined by --disable-autodetect and
# with it thirty-odd decoders, libopenmpt never asked for, network demuxers present on one side
# only, and the entire encoder and muxer set being compiled into a reader. See the FFmpeg checklist
# in docs/third-party.md.
#
# The divergences that remain are real and expected -- the hardware accelerators, Media Foundation
# and SChannel are Windows-only by nature, and Linux alone writes movies with FFmpeg's own encoders --
# so the guard is not "no divergence" but "no divergence that has not been accounted for". The accepted
# set is checked in beside the Windows configuration, and any change to it fails until someone looks and
# re-records it.
#
#   python tools/compare_ffmpeg_config.py            compare, and fail on an unaccounted difference
#   python tools/compare_ffmpeg_config.py --update   re-record the accepted set

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

# dd.py, beside this script, decides where a Linux build of this checkout goes.
from dd import linux_build_dir

REPO_ROOT = Path(__file__).resolve().parent.parent

# Both platforms split their switches across two generated headers, and the component list -- every
# decoder, demuxer, encoder and muxer, which is what this comparison is for -- is in the second.
# Windows' headers, one per architecture plus a shared component list, are checked in; Linux generates
# both into the build's staging directory.
LIBFILES_DIR = REPO_ROOT.parent / "libfiles"
LINUX_CACHE = linux_build_dir() / "CMakeCache.txt"
if LINUX_CACHE.is_file():
    for line in LINUX_CACHE.read_text(encoding="utf-8").splitlines():
        if line.startswith("libfiles_SOURCE_DIR:STATIC="):
            LIBFILES_DIR = Path(line.split("=", 1)[1])
            break
WINDOWS_DIR = LIBFILES_DIR / "cmake" / "media" / "ffmpeg-windows"
WINDOWS_HEADERS = ("config-x64.h", "config_components.h")

LINUX_DIR = linux_build_dir() / "third-party" / "ffmpeg" / "src"
LINUX_HEADERS = ("config.h", "config_components.h")

BASELINE = REPO_ROOT / "cmake" / "vendored" / "ffmpeg-config-divergence.txt"

DEFINE = re.compile(r"^#define\s+(CONFIG_[A-Z0-9_]+)\s+(\S+)")

# Linux writes movies with FFmpeg's own encoders - AV1 by libaom, AAC by FFmpeg's native encoder - where
# Windows asks Media Foundation, so Linux has these on and Windows, whose checked-in configuration has no
# encoder, does not: the two encoders, libaom, and the parts of libavcodec an encoder is made of (the
# audio frame queue and LPC the AAC encoder selects, and the encoder machinery and its frame threading
# that any encoder brings). docs/movie.md owns why, and docs/third-party.md the configure line, in
# libfiles' cmake/media/FFmpeg.cmake.
MOVIE_WRITER = frozenset({
    "CONFIG_AAC_ENCODER",
    "CONFIG_AUDIO_FRAME_QUEUE",
    "CONFIG_ENCODERS",
    "CONFIG_FRAME_THREAD_ENCODER",
    "CONFIG_LIBAOM",
    "CONFIG_LIBAOM_AV1_ENCODER",
    "CONFIG_LPC",
    "CONFIG_QPFILE",
})

# What a format is: a switch for a decoder, demuxer, encoder or muxer. One of these on a single platform
# is a format that platform reads or writes and the other does not, unless it is a movie writer's.
FORMAT = re.compile(r"^CONFIG_[A-Z0-9_]+_(DECODER|ENCODER|DEMUXER|MUXER)$")

# The documentation targets. Both configure lines pass --disable-doc, so nothing these control is
# built on either platform, let alone compiled into Diffractor. They are nevertheless autodetected
# rather than chosen: FFmpeg makes doc depend on the pages instead of the pages on doc, so each one
# follows whether perl, pod2man and texi2html happen to be installed where configure ran. Comparing
# them reports the build machine's package list as though it were a difference in the product.
IGNORED = frozenset({
    "CONFIG_HTMLPAGES",
    "CONFIG_MANPAGES",
    "CONFIG_PODPAGES",
    "CONFIG_TXTPAGES",
})

# The timer libavutil/timer.h gives checkasm and FFmpeg's developers. configure turns on Linux's perf events for it on
# Arm alone, and nothing Diffractor calls reads that timer, so comparing an aarch64 build with the x64 configuration
# checked in for Windows would report the build machine's architecture as a difference in the product.
ARCHITECTURE = frozenset({
    "CONFIG_LINUX_PERF",
})


def enabled_switches(directory: Path, headers: tuple[str, ...]) -> set[str]:
    """The CONFIG_* switches this configuration turns on, across all of its headers."""
    enabled = set()

    for name in headers:
        path = directory / name

        if not path.exists():
            sys.exit(
                f"{path} does not exist.\n"
                "The Linux configuration is generated by the build, so build first:\n"
                "  python3 tools/dd.py build --config Release"
            )

        for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
            match = DEFINE.match(line)
            if match and match.group(2) != "0" and match.group(1) not in IGNORED | ARCHITECTURE:
                enabled.add(match.group(1))

    if not enabled:
        sys.exit(f"{directory} defines no enabled CONFIG_ switches, which cannot be right.")

    return enabled


def divergence(windows: set[str], linux: set[str]) -> list[str]:
    """The accounted-set format: one side and one switch per line, ordered so it diffs cleanly."""
    return sorted(f"WINDOWS {name}" for name in windows - linux) + sorted(
        f"LINUX {name}" for name in linux - windows
    )


def is_movie_writer(line: str) -> bool:
    """Whether a divergence line is one of those Linux has so that it can write movies."""
    side, name = line.split(" ", 1)
    return side == "LINUX" and name in MOVIE_WRITER


def stray_formats(lines: list[str]) -> list[str]:
    """The decoders, demuxers, encoders and muxers one platform has and the other does not, but for a movie writer's."""
    return [line for line in lines if FORMAT.match(line.split(" ", 1)[1]) and not is_movie_writer(line)]


def read_baseline(path: Path) -> list[str]:
    lines = []

    for line in path.read_text(encoding="utf-8").splitlines():
        stripped = line.strip()
        if stripped and not stripped.startswith("#"):
            lines.append(stripped)

    return lines


def write_baseline(path: Path, lines: list[str]) -> None:
    header = [
        "# FFmpeg configuration divergence, accepted.",
        "#",
        "# Generated by tools/compare_ffmpeg_config.py --update. Each line names the platform that",
        "# enables a switch the other does not. Read every line before re-recording: each should be",
        "# platform by nature -- the hardware accelerators, Media Foundation and SChannel on the",
        "# Windows side, glibc's iconv on the Linux side -- or the movie writer's, below. A decoder,",
        "# demuxer, encoder or muxer anywhere else is a defect rather than a divergence, which the tool",
        "# refuses to record, and so is anything that is merely a choice one side made.",
        "#",
        "# See docs/third-party.md, 'FFmpeg Configuration And Upgrade Checklist'.",
        "",
    ]
    writer = [line for line in lines if is_movie_writer(line)]
    body = [line for line in lines if not is_movie_writer(line)]

    if writer:
        body += [
            "",
            "# The movie writer. Linux writes movies with FFmpeg's own encoders - AV1 by libaom, AAC by",
            "# its native encoder - where Windows asks Media Foundation, whose encoders are the system's",
            "# and not FFmpeg's. Each line is an encoder, libaom, or what the encoders are made of.",
            "# docs/movie.md and docs/third-party.md say why.",
        ] + writer

    path.write_text("\n".join(header + body) + "\n", encoding="utf-8")


def main() -> int:
    parser = argparse.ArgumentParser(description="Compare the two FFmpeg configurations")
    parser.add_argument("--windows", type=Path, default=WINDOWS_DIR,
                        help="directory holding the checked-in Windows headers")
    parser.add_argument("--linux", type=Path, default=LINUX_DIR,
                        help="directory holding the headers the Linux build generated")
    parser.add_argument("--baseline", type=Path, default=BASELINE)
    parser.add_argument("--update", action="store_true", help="re-record the accepted set")
    args = parser.parse_args()

    current = divergence(
        enabled_switches(args.windows, WINDOWS_HEADERS),
        enabled_switches(args.linux, LINUX_HEADERS),
    )

    stray = stray_formats(current)

    if stray:
        print("A format one platform has and the other does not, which is a defect and not a divergence:")
        print()
        for line in stray:
            print(f"  ! {line}")
        print()
        print("Make the two configure lines agree. Only the movie writer's encoders differ on purpose;")
        print("a new one of those is named in MOVIE_WRITER, with docs/movie.md and docs/third-party.md.")
        return 1

    if args.update:
        write_baseline(args.baseline, current)
        print(f"Recorded {len(current)} accepted divergence(s) in {args.baseline}")
        return 0

    if not args.baseline.exists():
        print(f"{args.baseline} does not exist, so nothing is accounted for yet.")
        print("Review the divergence below, then record it with --update:")
        print()
        for line in current:
            print(f"  {line}")
        return 1

    accepted = read_baseline(args.baseline)
    appeared = [line for line in current if line not in accepted]
    resolved = [line for line in accepted if line not in current]

    if not appeared and not resolved:
        print(f"FFmpeg configurations agree, with {len(accepted)} accounted divergence(s).")
        return 0

    if appeared:
        print("New divergence. One platform enables these and the other does not:")
        print()
        for line in appeared:
            print(f"  + {line}")
        print()
        print("A decoder, demuxer or format here means the two configure lines have drifted.")

    if resolved:
        print("Accounted divergence that no longer exists, so the record is stale:")
        print()
        for line in resolved:
            print(f"  - {line}")

    print()
    print(f"Re-record with: python {Path(__file__).name} --update")
    return 1


if __name__ == "__main__":
    sys.exit(main())
