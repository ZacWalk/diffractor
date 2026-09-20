#!/usr/bin/env python3
# This file is part of the Diffractor photo and video organizer
# Copyright 2026  Zac Walker
#
# Purpose: The build dd does not do. dd (dd.ps1, with CMakePresets.json) builds Debug and Release x64 on
# Windows; this builds the 32-bit and Store binaries, which tools/diffractor.ps1 packages, every Windows
# architecture for CI, and the Linux application, and is the only place that knows how to bring a machine
# up to being able to build Diffractor.
#
# On Linux run it directly, python3 tools/dd.py <command>; on Windows tools/diffractor.ps1 runs it.

from __future__ import annotations

import argparse
import hashlib
import os
import platform
import re
import shutil
import subprocess
import sys
import textwrap
import xml.etree.ElementTree as ElementTree
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent

# Build tooling. Everything Diffractor cannot be compiled without.
APT_TOOLCHAIN = [
    "build-essential",
    "cmake",
    "ninja-build",
    "pkg-config",
    "ccache",
    "nasm",  # FFmpeg and dav1d assembly
    "python3",
    "git",
    "git-lfs",  # exe/test fixtures are LFS objects, see .gitattributes
]

# System copies of fetched libraries, used during bring-up. These are a convenience: the shipped
# build fetches and builds its own (see docs/third-party.md). FFmpeg is deliberately absent because
# it is upstream FFmpeg at the commit cmake/dd-dependencies.json pins, configured for Diffractor, and must
# never come from a distribution.
APT_DEPENDENCIES = [
    "zlib1g-dev",
    "libpng-dev",
    "libsqlite3-dev",
    "libwebp-dev",
    "libarchive-dev",
    "libminizip-dev",  # util_zip.c
]

# libdesktop-render's window layer: Pango sets text, and SDL3, built from its pin, drives X11 and
# Wayland through these system libraries. .github/workflows/linux.yml installs them, then the platform's.
APT_WINDOW_LAYER = [
    "libpango1.0-dev",
    "libfontconfig-dev",
    "libfreetype-dev",
    "libx11-dev",
    "libxext-dev",
    "libxrandr-dev",
    "libxcursor-dev",
    "libxfixes-dev",
    "libxi-dev",
    "libxss-dev",
    "libxtst-dev",
    "libxkbcommon-dev",
    "libwayland-dev",
    "wayland-protocols",
    "libegl-dev",
    "libgl-dev",
    "libgles-dev",
    "libdrm-dev",
    "libgbm-dev",
    "libdecor-0-dev",
    "libdbus-1-dev",
    "libudev-dev",
]

# libdesktop-platform's services on Linux, which the default build cannot do without either: the web client is the
# system's libcurl, SDL3 builds its PulseAudio, ALSA and PipeWire audio backends only where these development packages
# are installed, and a phone or camera is reached over MTP through libmtp, which speaks USB through libusb. JPEG
# decoding shares libfiles' static libjpeg-turbo, so no system libjpeg-dev is needed. .github/workflows/linux.yml
# installs them after the window layer's.
APT_PLATFORM_SERVICES = [
    "libcurl4-openssl-dev",  # the web client; the build fails without it
    "libpulse-dev",  # SDL3's PulseAudio backend
    "libasound2-dev",  # SDL3's ALSA backend
    "libpipewire-0.3-dev",  # SDL3's PipeWire backend
    "libmtp-dev",  # portable devices over MTP
    "libusb-1.0-0-dev",  # libmtp's transport
]


def is_windows() -> bool:
    return platform.system() == "Windows"


def on_windows_drive(path: Path) -> bool:
    """Whether path lies on a Windows drive that WSL mounted, as /mnt/c is.

    A build tree there is slow, and CMake's FetchContent cannot rename the directories it extracts
    into it: Windows refuses with "Permission denied" while anything holds a handle in them.
    """
    try:
        mounts = Path("/proc/self/mounts").read_text().splitlines()
    except OSError:
        return False

    text = str(path)
    best, kind = "", ""
    for line in mounts:
        fields = line.split()
        if len(fields) < 3:
            continue
        point = fields[1].replace("\\040", " ")
        inside = text == point or text.startswith(point.rstrip("/") + "/")
        if inside and len(point) > len(best):
            best, kind = point, fields[2]
    return kind in ("9p", "drvfs")


def linux_build_dir() -> Path:
    """Where a Linux build of this checkout goes.

    A Windows checkout built from WSL builds on WSL's own filesystem instead, one tree per checkout.
    tools/compare_ffmpeg_config.py reads FFmpeg's generated configuration from here too.
    """
    if on_windows_drive(REPO_ROOT):
        cache = Path(os.environ.get("XDG_CACHE_HOME") or Path.home() / ".cache")
        return cache / "diffractor" / str(REPO_ROOT).strip("/").replace("/", "-") / "linux-build"
    return REPO_ROOT / "tmp" / "linux-build"


def build_dir(args: argparse.Namespace) -> Path:
    """One directory per host, architecture and product, not per configuration.

    The configuration is a CMake cache entry rather than part of the path, so that `test` after
    `build --config Release` finds the binary that was just built. cmd_build reconfigures when
    the cached configuration differs from the requested one, which is what makes that safe.

    The Store variant does get its own directory. It differs by a CMake option rather than by build
    type, so sharing one would need that option in the same staleness check, and a Store build that
    silently came out without WINSTORE would ship an application-owned updater into the Store.
    """
    if not is_windows():
        return linux_build_dir()

    name = f"win-build-{getattr(args, 'arch', 'x64')}"
    if getattr(args, "winstore", False):
        name += "-store"

    return REPO_ROOT / "tmp" / name


def binary_path(args: argparse.Namespace, *, tests: bool = False) -> Path:
    """Where the build puts the executable, under the name the rest of the toolchain expects."""
    if not is_windows():
        return build_dir(args) / ("diffractor-tests" if tests else "diffractor")

    stem = {"x64": "diffractor64", "x86": "diffractor32"}.get(args.arch, "diffractor-arm64")

    # The Store package ships one binary called diffractor.exe, and it is Release only.
    if getattr(args, "winstore", False) and args.arch != "arm64":
        stem = "diffractor"
    if tests:
        stem += "-tests"
    if args.config == "Debug":
        stem += "-d"

    return REPO_ROOT / "exe" / f"{stem}.exe"


# The Visual Studio architecture argument for a given target, host x64 assumed.
VCVARS_ARCH = {"x64": "x64", "x86": "x64_x86", "arm64": "x64_arm64"}

_msvc_env_cache: dict[str, dict[str, str]] = {}


def msvc_environment(arch: str) -> dict[str, str]:
    """The environment cl.exe, link.exe, rc.exe and the SDK need.

    Ninja does not set this up the way a Visual Studio generator does, and one generator on both
    hosts is worth more than avoiding this: it means a Linux failure and a Windows failure are the
    same kind of failure. vcvarsall is run once and its environment captured, rather than shelling
    through cmd for every compiler invocation.
    """
    if arch in _msvc_env_cache:
        return _msvc_env_cache[arch]

    program_files = os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")
    vswhere = Path(program_files) / "Microsoft Visual Studio" / "Installer" / "vswhere.exe"

    if not vswhere.exists():
        sys.exit(f"{vswhere} not found. Install Visual Studio with the C++ workload.")

    found = subprocess.run(
        [str(vswhere), "-latest", "-products", "*",
         "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
         "-property", "installationPath"],
        capture_output=True, text=True,
    )
    install = found.stdout.strip().splitlines()

    if not install:
        sys.exit("No Visual Studio install with the C++ tools was found.")

    vcvarsall = Path(install[0]) / "VC" / "Auxiliary" / "Build" / "vcvarsall.bat"

    if not vcvarsall.exists():
        sys.exit(f"{vcvarsall} not found.")

    say(f"  $ \"{vcvarsall}\" {VCVARS_ARCH[arch]}")

    # The marker separates vcvarsall's own chatter from the environment dump; without it a banner
    # line containing '=' would be read as a variable.
    #
    # Passed as one string with shell=True rather than as a list: a list goes through
    # list2cmdline, which backslash-escapes the quotes around the path and leaves cmd looking for
    # a program called '\"C:\Program'.
    marker = "__DIFFRACTOR_ENV__"
    dumped = subprocess.run(
        f'"{vcvarsall}" {VCVARS_ARCH[arch]} >nul && echo {marker} && set',
        shell=True, capture_output=True, text=True,
    )

    if dumped.returncode != 0:
        sys.exit(f"vcvarsall failed:\n{dumped.stdout}\n{dumped.stderr}")

    environment = dict(os.environ)
    seen_marker = False

    for line in dumped.stdout.splitlines():
        if not seen_marker:
            seen_marker = line.strip() == marker
            continue
        name, separator, value = line.partition("=")
        if separator:
            environment[name] = value

    if not seen_marker:
        sys.exit("vcvarsall produced no environment.")

    _msvc_env_cache[arch] = environment
    return environment


def build_environment(args: argparse.Namespace) -> dict[str, str] | None:
    return msvc_environment(args.arch) if is_windows() else None


def say(message: str) -> None:
    print(message, flush=True)


def run(command: list[str], cwd: Path | None = None, check: bool = True,
        env: dict[str, str] | None = None) -> int:
    say("  $ " + " ".join(command))
    result = subprocess.run(command, cwd=str(cwd or REPO_ROOT), env=env)
    if check and result.returncode != 0:
        sys.exit(result.returncode)
    return result.returncode


def missing_apt_packages(packages: list[str]) -> list[str]:
    missing = []
    for package in packages:
        installed = subprocess.run(
            ["dpkg-query", "-W", "-f=${Status}", package],
            capture_output=True,
            text=True,
        )
        if "install ok installed" not in installed.stdout:
            missing.append(package)
    return missing


def configure_git_for_mirrored_tree() -> None:
    """Stop git misreporting a working tree copied from Windows.

    Two things make the whole tree look modified, and neither is a real change: the Windows
    checkout has core.autocrlf=true so every text file holds CRLF, and exe/test is Git LFS, so
    without the filter git compares real bytes against a pointer blob. Left alone, a commit from
    here would rewrite every text file and replace every LFS pointer with a raw binary.
    """
    if not (REPO_ROOT / ".git").exists():
        return

    run(["git", "config", "core.autocrlf", "true"], check=False)

    if shutil.which("git-lfs"):
        run(["git", "lfs", "install", "--local"], check=False)
    else:
        say("  git-lfs not found: exe/test fixtures will look modified and must not be committed.")


# -------------------------------------------------------------------------------------------
# Commands
# -------------------------------------------------------------------------------------------

def cmd_setup(args: argparse.Namespace) -> None:
    """Install the toolchain and the system packages the build resolves against."""
    if is_windows():
        say("")
        say("Windows setup is Visual Studio with the C++ workload, plus CMake and Ninja, which")
        say("that workload installs. nasm is fetched while configuring when none is on the path.")
        say("Nothing to do here.")
        say("")
        cmd_info(args)
        return

    if not shutil.which("apt-get"):
        sys.exit("setup currently understands apt only. Install the equivalents by hand:\n"
                 f"  toolchain:    {' '.join(APT_TOOLCHAIN)}\n"
                 f"  window layer: {' '.join(APT_WINDOW_LAYER)}\n"
                 f"  platform:     {' '.join(APT_PLATFORM_SERVICES)}\n"
                 f"  dependencies: {' '.join(APT_DEPENDENCIES)}")

    wanted = APT_TOOLCHAIN + APT_WINDOW_LAYER + APT_PLATFORM_SERVICES + APT_DEPENDENCIES
    missing = missing_apt_packages(wanted)

    say("")
    say(f"Diffractor setup  ({len(wanted) - len(missing)}/{len(wanted)} already present)")
    say("")

    for package in wanted:
        say(f"  {'MISSING' if package in missing else 'ok     '}  {package}")

    say("")

    if not missing:
        say("Nothing to install.")
        return

    if args.check:
        say(f"{len(missing)} package(s) missing. Run 'python3 tools/dd.py setup' to install them.")
        sys.exit(1)

    say("Installing. This needs sudo and will prompt for your password.")
    say("")
    run(["sudo", "apt-get", "update"])
    run(["sudo", "apt-get", "install", "-y", *missing])
    say("")
    say("Configuring git for a working tree mirrored from Windows.")
    configure_git_for_mirrored_tree()
    say("")
    say("Setup complete. Next: python3 tools/dd.py build")


def find_ninja() -> str | None:
    """Ninja ships inside the Visual Studio C++ workload but is not put on the path."""
    found = shutil.which("ninja")
    if found or not is_windows():
        return found

    for root in (os.environ.get("ProgramFiles", r"C:\Program Files"),
                 os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")):
        pattern = "Microsoft Visual Studio/*/*/Common7/IDE/CommonExtensions/Microsoft/CMake/Ninja/ninja.exe"
        for candidate in sorted(Path(root).glob(pattern), reverse=True):
            return str(candidate)

    return None


def find_cmake() -> str:
    found = shutil.which("cmake")
    if found or not is_windows():
        return found or "cmake"

    for root in (os.environ.get("ProgramFiles", r"C:\Program Files"),
                 os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")):
        pattern = "Microsoft Visual Studio/*/*/Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe"
        for candidate in sorted(Path(root).glob(pattern), reverse=True):
            return str(candidate)

    return "cmake"


def cmd_configure(args: argparse.Namespace) -> None:
    ninja = find_ninja()
    generator = "Ninja" if ninja else ("NMake Makefiles" if is_windows() else "Unix Makefiles")

    if not ninja:
        say("ninja not found, falling back. Install it for the faster build.")

    command = [
        find_cmake(),
        "-S", str(REPO_ROOT),
        "-B", str(build_dir(args)),
        "-G", generator,
        f"-DCMAKE_BUILD_TYPE={args.config}",
        # The interpreter running this, which libmug's tools/models.py, run by the build, then runs under too.
        f"-DPython3_EXECUTABLE={sys.executable}",
    ]

    if ninja and Path(ninja).is_absolute():
        command.append(f"-DCMAKE_MAKE_PROGRAM={ninja}")

    if getattr(args, "winstore", False):
        command.append("-DDIFFRACTOR_WINSTORE=ON")

    command += [f"-D{d}" for d in (args.define or [])]
    run(command, env=build_environment(args))


def cached_build_type(directory: Path) -> str | None:
    cache = directory / "CMakeCache.txt"

    if not cache.exists():
        return None

    for line in cache.read_text(errors="replace").splitlines():
        if line.startswith("CMAKE_BUILD_TYPE:"):
            return line.partition("=")[2].strip()

    return None


def cmd_build(args: argparse.Namespace) -> None:
    directory = build_dir(args)

    # Reconfigure when the configuration changes as well as when there is none. A single-config
    # generator bakes the build type into the cache, so building Release over a Debug cache would
    # silently produce Debug again.
    if cached_build_type(directory) != args.config:
        cmd_configure(args)

    run([find_cmake(), "--build", str(directory), "-j", str(args.jobs)],
        env=build_environment(args))
    say("")
    say(f"Built {binary_path(args)}")


def cmd_run(args: argparse.Namespace) -> None:
    binary = binary_path(args)
    if not binary.exists():
        sys.exit(f"{binary} does not exist. Run 'python3 tools/dd.py build' first.")
    run([str(binary), *args.rest], check=False)


def cmd_linux(args: argparse.Namespace) -> None:
    """Build the Linux application and run it: from Windows inside WSL, whose WSLg shows the window."""
    if is_windows():
        if not shutil.which("wsl"):
            sys.exit("linux needs WSL. Install it with 'wsl --install', then run 'python3 tools/dd.py setup' inside it.")
        forwarded = ["--config", args.config, *args.rest]
        sys.exit(run(["wsl", "--cd", str(REPO_ROOT), "--exec", "python3", "tools/dd.py", "linux", *forwarded],
                     check=False))

    # The packages the default build cannot do without; the bring-up conveniences are not needed.
    if shutil.which("dpkg-query"):
        missing = missing_apt_packages(APT_TOOLCHAIN + APT_WINDOW_LAYER + APT_PLATFORM_SERVICES)
        if missing:
            sys.exit(f"Missing {' '.join(missing)}. Run 'python3 tools/dd.py setup' in this Linux shell; it needs sudo.")

    if not os.environ.get("WAYLAND_DISPLAY") and not os.environ.get("DISPLAY"):
        sys.exit("No display: neither WAYLAND_DISPLAY nor DISPLAY is set. Under WSL, WSLg provides both.")

    cmd_build(args)
    say("")
    cmd_run(args)


def cmd_test(args: argparse.Namespace) -> None:
    binary = binary_path(args, tests=bool(args.rest))
    if not binary.exists():
        sys.exit(f"{binary} does not exist. Run 'python3 tools/dd.py build' first.")
    if not args.rest:
        ctest = str(Path(find_cmake()).with_name("ctest"))
        sys.exit(run([ctest, "--test-dir", str(build_dir(args)), "-R", r"^diffractor\.",
                      "--output-on-failure", "--no-tests=error"], check=False))
    # '/' begins a path, not a switch, outside Windows.
    switch = "/test" if is_windows() else "--test"
    sys.exit(run([str(binary), switch, *args.rest], check=False))


def cmd_clean(args: argparse.Namespace) -> None:
    directory = build_dir(args)
    if directory.exists():
        say(f"Removing {directory}")
        shutil.rmtree(directory)
    else:
        say("Nothing to clean.")


def cmd_info(args: argparse.Namespace) -> None:
    say("")
    say(f"  repo         {REPO_ROOT}")
    say(f"  build dir    {build_dir(args)}")
    say(f"  binary       {binary_path(args)}")
    say(f"  host         {platform.system()} {platform.release()}")
    say(f"  target       {args.arch} {args.config}")
    say(f"  python       {platform.python_version()}")
    say("")

    say(f"  {'cmake':<12} {find_cmake()}")
    say(f"  {'ninja':<12} {find_ninja() or 'MISSING'}")

    tools = ("cl", "nasm") if is_windows() else ("g++", "clang++", "pkg-config", "ccache", "nasm")
    for tool in tools:
        found = shutil.which(tool)
        say(f"  {tool:<12} {found or 'MISSING'}")

    say("")


# -------------------------------------------------------------------------------------------
# Debian package
# -------------------------------------------------------------------------------------------

DEB_PACKAGE = "diffractor"

# Libraries the binary loads while it runs rather than links, named by the stem of their soname. SDL3, built static
# from libdesktop's pin, loads its video and audio backends this way, and libdesktop loads the X screen saver extension;
# dpkg-shlibdeps sees only what is linked, so these are stated here. JPEG decoding shares libfiles' static
# libjpeg-turbo, so no system libjpeg is loaded or depended on. What a window needs on X11 or Wayland is a dependency,
# the rest a recommendation. A library the binary does not name is skipped, so a backend SDL stops loading drops out
# by itself; KMSDRM, Vulkan, the tray and the rest SDL could load are neither, as Diffractor never asks for them.
DEB_RUNTIME_DEPENDS = ("libX11", "libXext", "libXcursor", "libXi", "libXrandr", "libXfixes", "libXss",
                       "libxkbcommon", "libwayland-client", "libwayland-cursor", "libwayland-egl", "libEGL",
                       "libGLESv2", "libGL", "libasound")
DEB_RUNTIME_RECOMMENDS = ("libpulse", "libpipewire-0.3", "libdecor-0", "libdbus-1", "libXtst")


def app_version() -> str:
    """The version the application reports: df_app_version_text and df_app_build_text in src/app_version.c."""
    text = (REPO_ROOT / "src" / "app_version.c").read_text(encoding="utf-8")
    version = re.search(r'df_app_version_text\s*\([^)]*\)\s*\{\s*return\s+df_cs\("([0-9.]+)"\)', text)
    build = re.search(r'df_app_build_text\s*\([^)]*\)\s*\{\s*return\s+df_cs\("([0-9]+)"\)', text)
    if not version or not build:
        sys.exit("src/app_version.c has no df_app_version_text or df_app_build_text to version the package by")
    return f"{version.group(1)}.{build.group(1)}"


def embedded_sonames(binary: Path) -> set[str]:
    """The sonames written into the binary as strings: what it, and SDL inside it, hand to dlopen."""
    found = re.findall(rb"(?<![A-Za-z0-9_+.-])(lib[A-Za-z0-9_+-]+(?:\.[A-Za-z0-9_+-]+)*?\.so(?:\.[0-9]+)*)\x00",
                       binary.read_bytes())
    return {name.decode() for name in found}


def soname_stem(soname: str) -> str:
    return soname.split(".so", 1)[0]


def soname_packages(sonames: set[str], stems: tuple[str, ...], required: bool) -> list[str]:
    """The packages that install, on this machine, the sonames whose stems are listed."""
    multiarch = subprocess.run(["dpkg-architecture", "-qDEB_HOST_MULTIARCH"], capture_output=True, text=True,
                               check=True).stdout.strip()
    # dpkg records the path a package ships, the merged /usr one on current releases and /lib on older ones.
    directories = (f"/usr/lib/{multiarch}", f"/lib/{multiarch}", "/usr/lib", "/lib")

    packages: list[str] = []
    for soname in sorted(s for s in sonames if soname_stem(s) in stems):
        owner = None
        for directory in directories:
            query = subprocess.run(["dpkg", "-S", f"{directory}/{soname}"], capture_output=True, text=True)
            if query.returncode == 0:
                owner = query.stdout.split(":", 1)[0].strip()
                break
        if not owner:
            message = f"{soname}, which the binary loads, is not installed here, so no package can be named for it"
            if required:
                sys.exit(message + ". Run 'python3 tools/dd.py setup'.")
            say(f"  warning: {message}")
            continue
        if owner not in packages:
            packages.append(owner)
    return packages


def shlib_depends(binary: Path, work: Path) -> list[str]:
    """What dpkg-shlibdeps says the linked libraries need: their packages, at the oldest versions that serve.

    It reads work/debian/control and expects the binary staged beneath work/debian/<package>, as a source package
    lays one out.
    """
    (work / "debian" / "control").write_text(
        f"Source: {DEB_PACKAGE}\n\nPackage: {DEB_PACKAGE}\nArchitecture: any\n", encoding="utf-8")
    result = subprocess.run(["dpkg-shlibdeps", "-O", str(binary.relative_to(work))], cwd=work, capture_output=True,
                            text=True)
    if result.stderr.strip():
        say(result.stderr.rstrip())
    if result.returncode != 0:
        sys.exit("dpkg-shlibdeps failed; it comes with dpkg-dev, which build-essential installs")
    line = next((text for text in result.stdout.splitlines() if text.startswith("shlibs:Depends=")), "")
    return [item.strip() for item in line.partition("=")[2].split(",") if item.strip()]


def deb_description() -> str:
    """The control file's description, from the AppStream metadata a software centre shows."""
    root = ElementTree.parse(REPO_ROOT / "packaging" / "linux" / "com.diffractor.Diffractor.metainfo.xml").getroot()
    description = root.find("description")
    lines = [" ".join((root.findtext("summary") or "").split())]
    for block in description if description is not None else []:
        if lines[1:]:
            lines.append(" .")
        if block.tag == "p":
            lines += [" " + text for text in textwrap.wrap(" ".join((block.text or "").split()), 78)]
        elif block.tag == "ul":
            # Two spaces make a line verbatim, so each item stays a line of its own.
            for item in block.findall("li"):
                wrapped = textwrap.wrap(" ".join((item.text or "").split()), 74)
                lines += ["  - " + wrapped[0]] + ["    " + text for text in wrapped[1:]]
    return "\n".join(lines)


def cmd_deb(args: argparse.Namespace) -> None:
    """Build the Release binary and package it as a .deb in the repository root, for the system it is built on."""
    if is_windows():
        if not shutil.which("wsl"):
            sys.exit("deb needs WSL. Install it with 'wsl --install', then run 'python3 tools/dd.py setup' inside it.")
        sys.exit(run(["wsl", "--cd", str(REPO_ROOT), "--exec", "python3", "tools/dd.py", "deb", *args.rest],
                     check=False))

    if not shutil.which("dpkg-deb") or not shutil.which("dpkg-shlibdeps"):
        sys.exit("deb builds a Debian package and needs dpkg-dev: run 'python3 tools/dd.py setup'.")
    if args.config != "Release":
        sys.exit("A package is made from the Release build; leave out --config.")

    cmd_build(args)

    version = app_version()
    architecture = subprocess.run(["dpkg", "--print-architecture"], capture_output=True, text=True,
                                  check=True).stdout.strip()
    name = f"{DEB_PACKAGE}_{version}_{architecture}"

    # Staged on the build's own file system, where modes and links are kept, never on a mounted Windows drive.
    work = build_dir(args) / "deb"
    if work.exists():
        shutil.rmtree(work)
    stage = work / "debian" / DEB_PACKAGE
    run([find_cmake(), "--install", str(build_dir(args)), "--prefix", "/usr"], env={**os.environ, "DESTDIR": str(stage)})

    binary = stage / "usr" / "lib" / "diffractor" / "diffractor"
    if not binary.exists():
        sys.exit(f"cmake --install left no {binary}")

    # The debug information vendored libraries carry (FFmpeg's configure compiles with -g) goes beside the package,
    # not in it. The symbol table stays, so a crash report still names functions, and the .debug file, which the
    # binary names and whose build id it shares, resolves a tester's report to source lines.
    debug = work / f"{name}.debug"
    run(["objcopy", "--only-keep-debug", str(binary), str(debug)])
    run(["strip", "--strip-debug", str(binary)])
    run(["objcopy", f"--add-gnu-debuglink={debug}", str(binary)])

    documents = stage / "usr" / "share" / "doc" / DEB_PACKAGE
    documents.mkdir(parents=True, exist_ok=True)
    (documents / "copyright").write_text(
        "Format: https://www.debian.org/doc/packaging-manuals/copyright-format/1.0/\n"
        "Upstream-Name: Diffractor\n"
        "Source: https://github.com/ZacWalk/diffractor\n"
        "\n"
        "Files: *\n"
        "Copyright: 2026 Zac Walker\n"
        "License: MPL-2.0\n"
        " Diffractor's licence, and the licences of the libraries it links statically, are in\n"
        " /usr/share/licenses/com.diffractor.Diffractor/.\n", encoding="utf-8")

    sonames = embedded_sonames(binary)
    # dpkg-shlibdeps finds the package's root by its DEBIAN directory.
    control = stage / "DEBIAN"
    control.mkdir()
    depends = shlib_depends(binary, work)
    named = {item.split(" ", 1)[0] for item in depends}
    depends += [package for package in soname_packages(sonames, DEB_RUNTIME_DEPENDS, True) if package not in named]
    named = {item.split(" ", 1)[0] for item in depends}
    recommends = [package for package in soname_packages(sonames, DEB_RUNTIME_RECOMMENDS, False)
                  if package not in named]

    files = [path for path in sorted(stage.rglob("*")) if path.is_file() and not path.is_symlink()]
    installed_kib = (sum(path.stat().st_size for path in files) + 1023) // 1024

    fields = [
        f"Package: {DEB_PACKAGE}",
        f"Version: {version}",
        f"Architecture: {architecture}",
        "Maintainer: Zac Walker <181544+ZacWalk@users.noreply.github.com>",
        f"Installed-Size: {installed_kib}",
        f"Depends: {', '.join(depends)}",
    ]
    if recommends:
        fields.append(f"Recommends: {', '.join(recommends)}")
    fields += [
        "Section: graphics",
        "Priority: optional",
        "Homepage: https://www.diffractor.com",
        f"Description: {deb_description()}",
    ]
    (control / "control").write_text("\n".join(fields) + "\n", encoding="utf-8")

    (control / "md5sums").write_text("".join(
        f"{hashlib.md5(path.read_bytes()).hexdigest()}  {path.relative_to(stage).as_posix()}\n" for path in files),
        encoding="utf-8")

    package = work / f"{name}.deb"
    run(["dpkg-deb", "--build", "--root-owner-group", "-Zxz", str(stage), str(package)])
    target = REPO_ROOT / package.name
    shutil.copyfile(package, target)
    shutil.copyfile(debug, REPO_ROOT / debug.name)

    say("")
    say((control / "control").read_text(encoding="utf-8"))
    say(f"Built {target}")
    say(f"  and {REPO_ROOT / debug.name}, its debug information, for resolving crash reports")
    say(f"Install it with: sudo apt install ./{package.name}")


COMMANDS = {
    "setup": cmd_setup,
    "configure": cmd_configure,
    "build": cmd_build,
    "run": cmd_run,
    "linux": cmd_linux,
    "deb": cmd_deb,
    "test": cmd_test,
    "clean": cmd_clean,
    "info": cmd_info,
}


def main() -> None:
    parser = argparse.ArgumentParser(prog="tools/dd.py", description="Diffractor's Linux, 32-bit and Store builds")
    parser.add_argument("command", choices=sorted(COMMANDS))
    parser.add_argument("--config", help="CMake build type (default: Debug; Release for linux and deb)")
    parser.add_argument("--arch", default="x64", choices=sorted(VCVARS_ARCH),
                        help="Windows target architecture (default: x64)")
    parser.add_argument("--winstore", action="store_true", help="build the Microsoft Store variant")
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    parser.add_argument("--define", "-D", action="append", help="extra -D passed to CMake")
    parser.add_argument("--check", action="store_true", help="report, do not change anything")
    parser.add_argument("--label", help="test label regex (available label: headless)")

    # Not a REMAINDER positional. REMAINDER takes everything after the command, including this
    # script's own options, so `tools/dd.py build --config Release` silently built Debug -- which is what
    # the Linux CI matrix was doing on both of its legs.
    args, args.rest = parser.parse_known_args()

    if args.label is not None:
        if args.command != "test":
            parser.error("--label is supported only by test")
        try:
            selected = re.search(args.label, "headless") is not None
        except re.error as error:
            parser.error(f"Invalid test label regex: {error}")
        if not selected:
            parser.error(f"No tests selected by label {args.label!r}. Available label: headless.")

    # Running the application to look at it wants the optimised build, as dd run does, and a package ships it.
    args.config = args.config or ("Release" if args.command in ("linux", "deb") else "Debug")

    # The Store variant is Release by definition; it is the Release configuration plus a define.
    if args.winstore:
        args.config = "Release"

    COMMANDS[args.command](args)


if __name__ == "__main__":
    main()
