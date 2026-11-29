#!/usr/bin/env python3
# This file is part of the Diffractor photo and video organizer
# Copyright 2026  Zac Walker
#
# Purpose: Fail when the installer edition imports a function Windows 7 SP1 lacks. The installer edition - the
# Release diffractor32.exe and diffractor64.exe, and any DLL shipped beside them - still runs on Windows 7 SP1, where
# one missing import stops the program before it starts: 126.0 called CreateFile2, which Windows 8 added (#169). A
# new call, a library or the compiler's own runtime can bring one in, and no build or test notices.
#
# dumpbin lists each binary's imports, delay-loaded ones too, and windows7-exports.txt beside this script lists what
# Windows 7 SP1 exports, as far as these binaries import it. An import it does not name fails, so a new one is looked
# at before it ships: one Windows 7 SP1 has is added to the list; one it lacks is reached through GetProcAddress
# instead, or kept out of the installer edition. The Store build, which needs Windows 10, is not checked. Passing is
# not certification: a function found through GetProcAddress, and how each function behaves on Windows 7, are not
# seen here.
#
#   python tools/check_windows7_imports.py exe/diffractor64.exe          check a binary and the DLLs beside it
#   python tools/check_windows7_imports.py --list exe/diffractor32.exe   and list every import

from __future__ import annotations

import argparse
import re
import shutil
import subprocess
import sys
from dataclasses import dataclass
from pathlib import Path

EXPORTS = Path(__file__).resolve().with_name("windows7-exports.txt")

# dumpbin /imports: a section header at two spaces, a DLL at four, its functions deeper. A function is a hint and a
# name, or an ordinal, and a delay-loaded one starts with the address of its thunk.
SECTION_HEADER = re.compile(r"^  \S")
IMPORTS_HEADER = "Section contains the following imports:"
DELAYED_HEADER = "Section contains the following delay load imports:"
DLL_HEADER = re.compile(r"^    (\S+)\s*$")
NAMED = re.compile(r"^\s+[0-9A-F]+ (\S+)$")
DELAYED_NAMED = re.compile(r"^\s+[0-9A-F]+\s+[0-9A-F]+ (\S+)$")
ORDINAL = re.compile(r"^\s+Ordinal\s+(\d+)$")
DELAYED_ORDINAL = re.compile(r"^\s+[0-9A-F]+\s+Ordinal\s+(\d+)$")


@dataclass(frozen=True)
class Import:
    dll: str
    # The function's name, or @ordinal for one imported by number, as windows7-exports.txt writes it.
    function: str
    delayed: bool


_dumpbin: str | None = None


def find_dumpbin() -> str:
    """dumpbin from the path, as in a Visual Studio prompt, or else from the Visual Studio the build uses."""
    global _dumpbin

    if _dumpbin:
        return _dumpbin

    found = shutil.which("dumpbin")

    if not found:
        # dd.py, beside this script, finds Visual Studio and captures its environment as the build does.
        from dd import msvc_environment

        environment = msvc_environment("x64")
        # The environment holds the PATH this process started with and, after it, the one vcvars made.
        paths = [value for name, value in environment.items() if name.upper() == "PATH"]
        found = shutil.which("dumpbin", path=paths[-1]) if paths else None

    if not found:
        sys.exit("dumpbin was not found: install Visual Studio with the C++ workload.")

    _dumpbin = found
    return found


def parse_imports(listing: str) -> list[Import]:
    """The imports in dumpbin /imports output."""
    imports: list[Import] = []
    delayed: bool | None = None
    dll = ""

    for line in listing.splitlines():
        line = line.rstrip()

        if SECTION_HEADER.match(line):
            text = line.strip()
            delayed = False if text == IMPORTS_HEADER else True if text == DELAYED_HEADER else None
            dll = ""
            continue

        if delayed is None:
            continue

        header = DLL_HEADER.match(line)

        if header:
            dll = header.group(1)
            continue

        if not dll:
            continue

        named = (DELAYED_NAMED if delayed else NAMED).match(line)
        ordinal = (DELAYED_ORDINAL if delayed else ORDINAL).match(line)

        if named:
            imports.append(Import(dll, named.group(1), delayed))
        elif ordinal:
            imports.append(Import(dll, f"@{int(ordinal.group(1))}", delayed))

    return imports


def read_imports(binary: Path) -> list[Import]:
    listed = subprocess.run([find_dumpbin(), "/nologo", "/imports", str(binary)], capture_output=True, text=True,
                            errors="replace")

    if listed.returncode != 0:
        raise RuntimeError(f"dumpbin could not read {binary}:\n{listed.stdout}{listed.stderr}")

    return parse_imports(listed.stdout)


def read_exports(path: Path = EXPORTS) -> dict[str, set[str]]:
    """windows7-exports.txt: each DLL, by its lower-case name, and the functions Windows 7 SP1 exports from it."""
    exported: dict[str, set[str]] = {}
    functions: set[str] | None = None

    for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        text = line.strip()

        if not text or text.startswith("#"):
            continue

        if text.startswith("[") and text.endswith("]"):
            functions = exported.setdefault(text[1:-1].strip().lower(), set())
        elif functions is None:
            raise ValueError(f"{path.name}:{number}: '{text}' comes before any [dll]")
        else:
            functions.add(text.split()[0])

    return exported


def lacking(imports: list[Import], exported: dict[str, set[str]]) -> list[Import]:
    """The imports Windows 7 SP1 lacks, as far as the list knows: those from a DLL it does not name, and the rest."""
    return [item for item in imports if item.function not in exported.get(item.dll.lower(), set())]


def describe(lacked: list[Import], exported: dict[str, set[str]]) -> list[str]:
    """A line for each DLL the list does not name, with what is imported from it, then one for each function."""
    unknown_dlls: dict[str, list[str]] = {}
    functions: list[str] = []

    for item in lacked:
        name = f"{item.function} (delay-loaded)" if item.delayed else item.function

        if item.dll.lower() in exported:
            functions.append(f"{item.dll} {name}")
        else:
            unknown_dlls.setdefault(item.dll, []).append(name)

    return [f"{dll}, not on the list at all: {', '.join(names)}" for dll, names in unknown_dlls.items()] + functions


def binaries_to_check(named: list[Path]) -> list[Path]:
    """Each binary named, and every DLL in its folder, since the packages take what they ship from there."""
    result: list[Path] = []
    seen: set[Path] = set()

    for binary in named:
        for path in [binary, *sorted(binary.parent.glob("*.dll"))]:
            if path.resolve() not in seen:
                seen.add(path.resolve())
                result.append(path)

    return result


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Fail on an import Windows 7 SP1 lacks.")
    parser.add_argument("binaries", nargs="+", type=Path, help="the installer edition's binaries")
    parser.add_argument("--list", action="store_true", help="list every import")
    args = parser.parse_args(argv)

    missing = [str(binary) for binary in args.binaries if not binary.is_file()]

    if missing:
        print(f"Not found: {', '.join(missing)}")
        return 2

    exported = read_exports()
    failed = 0
    unread = 0

    for binary in binaries_to_check(args.binaries):
        try:
            imports = read_imports(binary)
        except RuntimeError as error:
            print(error)
            return 2

        dlls = {item.dll.lower() for item in imports}
        print(f"{binary}: {len(imports)} imports from {len(dlls)} DLLs")

        if args.list:
            for item in sorted(imports, key=lambda i: (i.dll.lower(), i.function.lower())):
                print(f"  {item.dll} {item.function}{' (delay-loaded)' if item.delayed else ''}")

        # A binary always imports something, so none at all means the listing was not read: fail rather than pass.
        if not imports:
            print("  ! dumpbin listed no imports, so what this binary needs is unknown")
            unread += 1
            continue

        lacked = lacking(imports, exported)

        for line in describe(lacked, exported):
            print(f"  ! {line}")

        failed += len(lacked)

    if unread:
        print()
        print(f"FAIL: no imports were read from {unread} binary(ies).")

    if failed:
        print()
        print(f"FAIL: {failed} import(s) not among what tools/{EXPORTS.name} lists Windows 7 SP1 as exporting.")
        print("One Windows 7 SP1 has - its documentation names Windows 7 or earlier as the minimum supported client -")
        print(f"is added to {EXPORTS.name}; one it lacks is reached through GetProcAddress instead, or kept out of")
        print("the installer edition.")

    if unread or failed:
        return 1

    print("PASS: every import is one Windows 7 SP1 exports.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
