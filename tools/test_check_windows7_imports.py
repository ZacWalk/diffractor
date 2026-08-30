#!/usr/bin/env python3
# Purpose: Prove tools/check_windows7_imports.py can fail. Listings in dumpbin's own layout, 64-bit and 32-bit, are
# read as the check reads them: CreateFile2 (#169) and the other Windows 8 imports 1.27.5's binaries were found to
# make fail it against tools/windows7-exports.txt and CreateFileW passes, delay-loaded and by-number imports are read
# and judged like the rest, a DLL beside the binary is checked with it, and a listing with no imports fails rather
# than passing. No compiler or dumpbin is needed.

import contextlib
import io
import shutil
import unittest
import uuid
from pathlib import Path
from unittest.mock import patch

import check_windows7_imports as checker

# Plain imports, two by number, then delay-loaded ones, one by number, as dumpbin /imports lists a 64-bit binary.
LISTING_64 = """
Dump of file diffractor64.exe

File Type: EXECUTABLE IMAGE

  Section contains the following imports:

    KERNEL32.dll
             142988520 Import Address Table
             143F0F1E8 Import Name Table
                     0 time date stamp
                     0 Index of first forwarder reference

                          E1 CreateFileW
                          DF CreateFile2

    OLEAUT32.dll
             1429889B0 Import Address Table
             143F0F678 Import Name Table
                     0 time date stamp
                     0 Index of first forwarder reference

                             Ordinal     9
                             Ordinal  9999

  Section contains the following delay load imports:

    USER32.dll
              00000001 Characteristics
      0000000140044BC8 Address of HMODULE
      0000000140064018 Import Address Table
      0000000140040DA8 Import Name Table
      0000000140040FE0 Bound Import Name Table
      0000000000000000 Unload Import Name Table
                     0 time date stamp

                                    0000000140028E1F   26C MessageBoxW
                                    0000000140028E0D   1B4 GetDpiForWindow

    SHELL32.dll
              00000001 Characteristics
      0000000140044BD8 Address of HMODULE
      0000000140064040 Import Address Table
      0000000140040DD0 Import Name Table
      0000000140040FF8 Bound Import Name Table
      0000000000000000 Unload Import Name Table
                     0 time date stamp

                                    0000000140028F01       Ordinal   155

  Summary

      888000 .data
     2987000 .text
"""

# A 32-bit binary, whose listing can put its delay-loaded imports first.
LISTING_32 = """
Dump of file diffractor32.exe

File Type: EXECUTABLE IMAGE

  Section contains the following delay load imports:

    USER32.dll
              00000001 Characteristics
              0043358C Address of HMODULE
              0045200C Import Address Table
              00432570 Import Name Table
              00432750 Bound Import Name Table
              00000000 Unload Import Name Table
                     0 time date stamp

          0041EFAB             26C MessageBoxW

    SHELL32.dll
              00000001 Characteristics
              00433594 Address of HMODULE
              00452020 Import Address Table
              00432584 Import Name Table
              0043275C Bound Import Name Table
              00000000 Unload Import Name Table
                     0 time date stamp

          0041F1C8                 Ordinal   155

  Section contains the following imports:

    KERNEL32.dll
                434000 Import Address Table
                432A10 Import Name Table
                     0 time date stamp
                     0 Index of first forwarder reference

                          E1 CreateFileW

  Summary

        1000 .data
"""

# The seven imports of Windows 8 and later that 1.27.5's Release binaries were built with, in dumpbin's layout.
LISTING_WINDOWS_8 = """
  Section contains the following imports:

    KERNEL32.dll
             142988520 Import Address Table
             143F0F1E8 Import Name Table
                     0 time date stamp
                     0 Index of first forwarder reference

                          E1 CreateFileW
                          DF CreateFile2
                         2C9 GetSystemTimePreciseAsFileTime

    api-ms-win-core-synch-l1-2-0.dll
             142988FE0 Import Address Table
             143F0FCA8 Import Name Table
                     0 time date stamp
                     0 Index of first forwarder reference

                          3A WakeByAddressAll
                          38 WaitOnAddress

    api-ms-win-core-winrt-error-l1-1-1.dll
             142989008 Import Address Table
             143F0FCD0 Import Name Table
                     0 time date stamp
                     0 Index of first forwarder reference

                           B RoOriginateLanguageException

    api-ms-win-core-winrt-error-l1-1-0.dll
             142988FF8 Import Address Table
             143F0FCC0 Import Name Table
                     0 time date stamp
                     0 Index of first forwarder reference

                           2 RoFailFastWithErrorContext

    api-ms-win-core-winrt-l1-1-0.dll
             142989018 Import Address Table
             143F0FCE0 Import Name Table
                     0 time date stamp
                     0 Index of first forwarder reference

                           1 RoGetActivationFactory

  Summary

        1000 .data
"""


def imported(listing: str) -> list[tuple[str, str, bool]]:
    return [(item.dll, item.function, item.delayed) for item in checker.parse_imports(listing)]


def lacked(listing: str) -> list[str]:
    return [item.function for item in checker.lacking(checker.parse_imports(listing), checker.read_exports())]


class ListingTests(unittest.TestCase):
    def test_plain_delay_loaded_and_numbered_imports_are_read(self):
        self.assertEqual(
            [
                ("KERNEL32.dll", "CreateFileW", False),
                ("KERNEL32.dll", "CreateFile2", False),
                ("OLEAUT32.dll", "@9", False),
                ("OLEAUT32.dll", "@9999", False),
                ("USER32.dll", "MessageBoxW", True),
                ("USER32.dll", "GetDpiForWindow", True),
                ("SHELL32.dll", "@155", True),
            ],
            imported(LISTING_64),
        )

    def test_a_32_bit_listing_with_delay_loaded_imports_first_is_read(self):
        self.assertEqual(
            [
                ("USER32.dll", "MessageBoxW", True),
                ("SHELL32.dll", "@155", True),
                ("KERNEL32.dll", "CreateFileW", False),
            ],
            imported(LISTING_32),
        )


class WindowsSevenTests(unittest.TestCase):
    def test_create_file_2_fails_and_create_file_w_passes(self):
        missing = lacked(LISTING_64)
        self.assertIn("CreateFile2", missing)
        self.assertNotIn("CreateFileW", missing)

    def test_a_delay_loaded_import_is_judged_like_the_rest(self):
        missing = lacked(LISTING_64)
        self.assertIn("GetDpiForWindow", missing)
        self.assertNotIn("MessageBoxW", missing)

    def test_an_import_by_number_is_judged_by_its_number(self):
        missing = lacked(LISTING_64)
        self.assertIn("@9999", missing)
        self.assertNotIn("@9", missing)
        self.assertNotIn("@155", missing)

    def test_every_windows_8_import_found_in_the_release_binaries_fails(self):
        self.assertEqual(
            [
                "CreateFile2",
                "GetSystemTimePreciseAsFileTime",
                "WakeByAddressAll",
                "WaitOnAddress",
                "RoOriginateLanguageException",
                "RoFailFastWithErrorContext",
                "RoGetActivationFactory",
            ],
            lacked(LISTING_WINDOWS_8),
        )

    def test_a_dll_windows_7_lacks_is_named_once_with_what_it_supplies(self):
        listing = checker.parse_imports(LISTING_WINDOWS_8)
        exported = checker.read_exports()
        lines = checker.describe(checker.lacking(listing, exported), exported)
        self.assertIn("api-ms-win-core-synch-l1-2-0.dll, not on the list at all: WakeByAddressAll, WaitOnAddress",
                      lines)
        self.assertIn("KERNEL32.dll CreateFile2", lines)


class CheckTests(unittest.TestCase):
    def setUp(self):
        # Beside the repository's other temporary files, which git ignores.
        self.folder = Path(__file__).resolve().parent.parent / "tmp" / f"windows7-imports-{uuid.uuid4().hex}"
        self.folder.mkdir(parents=True)
        self.addCleanup(shutil.rmtree, self.folder, ignore_errors=True)
        self.listings: dict[str, str] = {}
        reading = patch.object(checker, "read_imports",
                               lambda binary: checker.parse_imports(self.listings[binary.name]))
        reading.start()
        self.addCleanup(reading.stop)

    def check(self, listings: dict[str, str]) -> tuple[int, str]:
        """Runs the check on diffractor64.exe in a folder holding a file for each listing, read as that listing."""
        for name, listing in listings.items():
            (self.folder / name).write_bytes(b"")
            self.listings[name] = listing

        output = io.StringIO()

        with contextlib.redirect_stdout(output):
            code = checker.main([str(self.folder / "diffractor64.exe")])

        return code, output.getvalue()

    def test_a_binary_importing_only_what_windows_7_has_passes(self):
        code, output = self.check({"diffractor64.exe": LISTING_32})
        self.assertEqual(0, code, output)

    def test_a_dll_beside_the_binary_is_checked_with_it(self):
        code, output = self.check({"diffractor64.exe": LISTING_32, "helper.dll": LISTING_64})
        self.assertEqual(1, code, output)
        self.assertIn("helper.dll", output)
        self.assertIn("KERNEL32.dll CreateFile2", output)

    def test_a_listing_with_no_imports_fails_rather_than_passing(self):
        code, output = self.check({"diffractor64.exe": "\nDump of file diffractor64.exe\n\nFile Type: EXECUTABLE IMAGE\n"})
        self.assertEqual(1, code, output)


if __name__ == "__main__":
    unittest.main()
