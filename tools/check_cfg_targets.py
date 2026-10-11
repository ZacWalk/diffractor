#!/usr/bin/env python3
# This file is part of the Diffractor photo and video organizer
# Copyright 2026  Zac Walker
#
# Purpose: Fail when an x64 program holds a function pointer, or a place longjmp returns to, that Control Flow Guard
# would refuse. Windows then ends the process, however valid the code is, and the build reports nothing. Debug, which
# does not link with /guard:cf, cannot show it. Three kinds are looked for:
#
# - A function whose address is taken but which the guard's table omits. Linked with /LTCG:incremental, Release lost 795
#   of FFmpeg's assembly routines from the table, and playing an MPEG-4 video closed the program.
# - A function the table lists as suppressed: never to be called through a pointer. Microsoft's runtime marks longjmp
#   so, and libpng called it through one, so a damaged PNG closed the program.
# - A setjmp whose return is missing from the guard's list of places longjmp may land.
#
# An address in data has a base relocation; one taken in code is the operand of a lea. A 32-bit program's jump tables
# look the same as its function pointers, so only x64 is read. Names come from the PDB beside the program, which must be
# there: only it tells a function from a label in the middle of one.
#
#   python tools/check_cfg_targets.py exe/diffractor64.exe

from __future__ import annotations

import argparse
import ctypes
import re
import struct
import sys
from pathlib import Path

PE32_PLUS = 0x20B
DIRECTORY_BASERELOC = 5
DIRECTORY_LOAD_CONFIG = 10
RELOCATION_DIR64 = 10
SECTION_EXECUTABLE = 0x20000000

# Offsets in IMAGE_LOAD_CONFIG_DIRECTORY64.
GUARD_TABLE = 128
GUARD_COUNT = 136
GUARD_FLAGS = 144
LONGJMP_TABLE = 176
LONGJMP_COUNT = 184
# IMAGE_GUARD_FLAG_FID_SUPPRESSED, in the byte after a table entry's address.
SUPPRESSED = 1
# The guard's own pointers, to the routines that make the check: called directly, so never in the table.
GUARD_OWN_POINTERS = (112, 120, 280, 288, 296)

LISTED = 40

# lea reg, [rip + disp32], and call rel32.
LEA = re.compile(rb"[\x48\x4c]\x8d[\x05\x0d\x15\x1d\x25\x2d\x35\x3d](?=.{4})", re.DOTALL)
CALL = re.compile(rb"\xe8(?=.{4})", re.DOTALL)
SETJMP = re.compile(r"_*(intrinsic_)?setjmp(ex)?")

# libpng's own two uses of longjmp: errors while it creates its struct, which cannot happen with the version it was
# built with, and while it frees a jmp_buf larger than its own, which nothing asks it for.
LONGJMP_NEVER_CALLED = {"png_create_png_struct", "png_free_jmpbuf"}


class Image:
    def __init__(self, path: Path):
        self.data = path.read_bytes()
        header = self.read("<I", 0x3C)
        optional = header + 24

        if self.data[header:header + 4] != b"PE\0\0" or self.read("<H", optional) != PE32_PLUS:
            raise ValueError(f"{path} is not an x64 program")

        self.base = self.read("<Q", optional + 24)
        self.directories = [struct.unpack_from("<II", self.data, optional + 112 + 8 * i) for i in range(16)]
        first = optional + self.read("<H", header + 20)
        self.sections = []

        for at in range(first, first + 40 * self.read("<H", header + 6), 40):
            size, rva, raw_size, raw = struct.unpack_from("<IIII", self.data, at + 8)
            executable = bool(self.read("<I", at + 36) & SECTION_EXECUTABLE)
            self.sections.append((rva, max(size, raw_size), raw, raw_size, executable))

    def read(self, layout: str, offset: int) -> int:
        return struct.unpack_from(layout, self.data, offset)[0]

    def is_code(self, rva: int) -> bool:
        return any(start <= rva < start + size and executable for start, size, _, _, executable in self.sections)

    def offset(self, rva: int) -> int:
        for start, _, raw, raw_size, _ in self.sections:
            if start <= rva < start + raw_size:
                return raw + rva - start

        raise ValueError(f"address {rva:#x} is not in the file")

    def guard(self) -> tuple[dict[int, int], set[int], set[int]]:
        """The functions the table lists with their flags, where longjmp may land, and the guard's own pointers."""
        rva, size = self.directories[DIRECTORY_LOAD_CONFIG]

        if not size:
            return {}, set(), set()

        config = self.offset(rva)
        length = self.read("<I", config)

        if length < GUARD_FLAGS + 4:
            return {}, set(), set()

        stride = 4 + (self.read("<I", config + GUARD_FLAGS) >> 28)

        def entries(table_at: int, count_at: int) -> dict[int, int]:
            table = self.read("<Q", config + table_at)

            if count_at + 8 > length or not table:
                return {}

            first = self.offset(table - self.base)
            places = range(first, first + self.read("<Q", config + count_at) * stride, stride)
            return {self.read("<I", at): self.data[at + 4] if stride > 4 else 0 for at in places}

        listed = entries(GUARD_TABLE, GUARD_COUNT)
        landings = set(entries(LONGJMP_TABLE, LONGJMP_COUNT))
        own = {self.read("<Q", config + at) - self.base for at in GUARD_OWN_POINTERS if at + 8 <= length}
        return listed, landings, own

    def code_pointers(self) -> list[tuple[int, int]]:
        """Each address of code stored in data: where it is stored, and what it points at."""
        rva, size = self.directories[DIRECTORY_BASERELOC]
        found = []

        if not size:
            return found

        at = self.offset(rva)
        end = at + size

        while at < end:
            page, length = struct.unpack_from("<II", self.data, at)

            if length < 8:
                break

            for (entry,) in struct.iter_unpack("<H", self.data[at + 8:at + length]):
                slot = page + (entry & 0xFFF)

                if entry >> 12 == RELOCATION_DIR64 and not self.is_code(slot):
                    target = self.read("<Q", self.offset(slot)) - self.base

                    if self.is_code(target):
                        found.append((slot, target))

            at += length

        return found

    def code_operands(self, instruction: re.Pattern[bytes]) -> list[tuple[int, int]]:
        """Each match of instruction whose 32-bit relative operand lands in code: where the next begins, and the target.
        Bytes that only look like the instruction are found too; what they point at is seldom a function."""
        found = []

        for start, _, raw, raw_size, executable in self.sections:
            if executable:
                code = self.data[raw:raw + raw_size]

                for match in instruction.finditer(code):
                    after = start + match.end() + 4
                    target = after + struct.unpack_from("<i", code, match.end())[0]

                    if self.is_code(target):
                        found.append((after, target))

        return found


class Names:
    """Function names from the PDB beside a program, or bare addresses without one."""

    def __init__(self, path: Path, base: int):
        self.base = base
        self.help = None

        if sys.platform != "win32":
            return

        handle, text, quad, dword = ctypes.c_void_p, ctypes.c_wchar_p, ctypes.c_uint64, ctypes.c_uint32
        self.help = ctypes.WinDLL("dbghelp")
        self.process = handle(1)
        self.help.SymInitializeW.argtypes = [handle, text, ctypes.c_int]
        self.help.SymLoadModuleExW.argtypes = [handle, handle, text, text, quad, dword, handle, dword]
        self.help.SymLoadModuleExW.restype = quad
        self.help.SymFromAddr.argtypes = [handle, quad, ctypes.POINTER(quad), handle]
        self.help.SymInitializeW(self.process, str(path.parent), 0)
        self.help.SymLoadModuleExW(self.process, None, str(path), None, base, 0, None, 0)

    def __call__(self, rva: int) -> str:
        if self.help:
            # SYMBOL_INFO: its size first, the room for the name at 80, and the name at 84.
            symbol = ctypes.create_string_buffer(88 + 512)
            struct.pack_into("<I", symbol, 0, 88)
            struct.pack_into("<I", symbol, 80, 511)
            past = ctypes.c_uint64()

            if self.help.SymFromAddr(self.process, self.base + rva, ctypes.byref(past), symbol):
                name = symbol.raw[84:].split(b"\0")[0].decode("utf-8", "replace")
                return f"{name}+{past.value:#x}" if past.value else name

        return f"{self.base + rva:#x}"


def refused(image: Image, name: Names) -> list[str]:
    """What the guard would end the program for, a line each."""
    listed, landings, own = image.guard()
    taken = {target: name(slot) for slot, target in image.code_pointers() if target not in listed and slot not in own}
    found = [f"{name(target)}, stored in {slot}, is not in the guard's table" for target, slot in sorted(taken.items())]
    suppressed = {target for target, flags in listed.items() if flags & SUPPRESSED}

    for slot, target in image.code_pointers():
        if target in suppressed:
            found.append(f"{name(target)}, stored in {name(slot)}, may not be called through a pointer")

    for after, target in image.code_operands(LEA):
        if target in listed and target not in suppressed:
            continue

        function = name(target)
        user = name(after - 1).split("+")[0]

        if target in suppressed:
            if function != "longjmp" or user not in LONGJMP_NEVER_CALLED:
                found.append(f"{function}, taken in {user}, may not be called through a pointer")
        # A label inside a function is not one. dav1d's assembly calls its own routines, and assembly is not checked.
        elif "+" not in function and not (function.startswith("dav1d_") and user.startswith("dav1d_")):
            found.append(f"{function}, taken in {user}, is not in the guard's table")

    calls = {}

    for after, target in image.code_operands(CALL):
        calls.setdefault(target, []).append(after)

    for target, places in calls.items():
        if SETJMP.fullmatch(name(target)):
            found += [f"longjmp may not land in {name(at)}, which calls setjmp" for at in places if at not in landings]

    return found


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Fail on a pointer or a longjmp Control Flow Guard would refuse.")
    parser.add_argument("program", type=Path, help="an x64 program linked with /guard:cf, with its PDB beside it")
    path = parser.parse_args(argv).program.resolve()

    try:
        image = Image(path)
        listed, landings, _ = image.guard()
        name = Names(path, image.base)

        if not listed:
            print(f"FAIL: {path} has no guard table; was it linked with /guard:cf?")
            return 1

        if not path.with_suffix(".pdb").is_file():
            print(f"FAIL: {path} has no PDB beside it to name its functions")
            return 2

        found = refused(image, name)
    except (OSError, ValueError, struct.error) as error:
        print(f"FAIL: {error}")
        return 2

    print(f"{path}: {len(listed)} guard table entries, {len(landings)} places for longjmp to land")

    for line in found[:LISTED]:
        print(f"  ! {line}")

    if len(found) > LISTED:
        print(f"  ! and {len(found) - LISTED} more")

    if found:
        print(f"FAIL: Control Flow Guard would end the program at {len(found)} place(s).")
        return 1

    print("PASS: Control Flow Guard refuses nothing the program calls through a pointer or jumps to.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
