"""Test setup's close and file checks without running setup or targeting real application windows."""

import ctypes as ct
from ctypes import wintypes as win
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import unittest
import uuid


CLASSES = ("DIFF_MAIN", "LIBDESKTOP_MAIN_diffractor", "libdesktop_next_diffractor")
NSIS = Path(r"C:\Program Files (x86)\NSIS\makensis.exe")


def window(name, refuse):
    """A private, invisible top-level window in a process that outlives its window."""
    class WindowClass(ct.Structure):
        _fields_ = [
            ("style", win.UINT), ("proc", ct.c_void_p), ("class_extra", ct.c_int), ("window_extra", ct.c_int),
            ("instance", win.HINSTANCE), ("icon", win.HICON), ("cursor", win.HANDLE), ("background", win.HBRUSH),
            ("menu", win.LPCWSTR), ("name", win.LPCWSTR),
        ]

    user = ct.WinDLL("user32", use_last_error=True)
    kernel = ct.WinDLL("kernel32")
    kernel.GetModuleHandleW.restype = win.HMODULE
    instance = kernel.GetModuleHandleW(None)
    klass = WindowClass(proc=ct.cast(user.DefWindowProcW, ct.c_void_p), instance=instance, name=name)
    user.CreateWindowExW.restype = win.HWND
    if not user.RegisterClassW(ct.byref(klass)):
        raise ct.WinError(ct.get_last_error())
    hwnd = user.CreateWindowExW(0, name, "", 0, 0, 0, 0, 0, None, None, win.HINSTANCE(instance), None)
    if not hwnd:
        raise ct.WinError(ct.get_last_error())
    print("ready", flush=True)
    msg = win.MSG()
    while user.GetMessageW(ct.byref(msg), None, 0, 0) > 0:
        if msg.message == 0x0010:  # WM_CLOSE
            print("close", flush=True)
            if not refuse:
                user.DestroyWindow(win.HWND(hwnd))
                time.sleep(0.35)
                return


@unittest.skipUnless(sys.platform == "win32" and NSIS.exists(), "requires Windows and NSIS")
class InstallerClose(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        scratch = tempfile.TemporaryDirectory()
        cls.addClassCleanup(scratch.cleanup)
        cls.root = Path(scratch.name)
        cls.folder = cls.root / "custom path"
        cls.folder.mkdir()
        cls.prefix = "fixture_" + uuid.uuid4().hex
        script = (Path(__file__).resolve().parents[1] / "installer" / "diff.nsi").read_text(encoding="utf-8-sig")
        macros = script[script.index("!macro CheckExecutable"):script.index("!macroend", script.index("!macro CloseDiffractor")) + 9]
        # Compile only the preflight, and refuse to run if any lookup could reach a real window.
        for name in CLASSES:
            macros = macros.replace(f'FindWindow $0 "{name}"', f'FindWindow $0 "{cls.prefix}{name}"')
        if macros.count("FindWindow") != len(CLASSES) or macros.count(f'FindWindow $0 "{cls.prefix}') != len(CLASSES):
            raise RuntimeError("Unexpected window lookup in installer preflight")
        probe = """!include WinMessages.nsh
!include LogicLib.nsh
!define PRODUCT32_EXE "test32.exe"
!define PRODUCT64_EXE "test64.exe"
Name "Close fixture"
SilentInstall silent
RequestExecutionLevel user
OutFile "probe.exe"
""" + macros + """
!insertmacro CloseDiffractor "."
Section
Call .CloseProgram
SetErrorLevel 23
SectionEnd
"""
        subprocess.run([NSIS, "/V2", "-"], input=probe.encode(), cwd=cls.root, check=True, timeout=30)

    def probe(self):
        # NSIS consumes the entire unquoted tail after /D=.
        command = f'"{self.root / "probe.exe"}" /D={self.folder}'
        return subprocess.run(command, cwd=self.root, timeout=12).returncode

    def start(self, name, mode):
        child = subprocess.Popen([sys.executable, __file__, self.prefix + name, mode],
                                 stdout=subprocess.PIPE, text=True)
        self.addCleanup(child.communicate, timeout=5)
        self.addCleanup(child.terminate)
        self.assertEqual(child.stdout.readline().strip(), "ready")
        return child

    def test_all_generations_exit_before_setup_continues(self):
        children = [self.start(name, "allow") for name in CLASSES]
        self.assertEqual(self.probe(), 23)
        for child in children:
            self.assertEqual(child.poll(), 0)
            self.assertEqual(child.stdout.read().splitlines(), ["close"])

    def test_silent_setup_aborts_on_veto(self):
        child = self.start(CLASSES[-1], "refuse")
        self.assertEqual(self.probe(), 2)
        self.assertIsNone(child.poll())
        child.terminate()
        self.assertEqual(child.communicate(timeout=5)[0].splitlines(), ["close"])

    def test_locked_executable_without_a_window(self):
        for name in ("test32.exe", "test64.exe"):
            target = self.folder / name
            target.write_bytes(b"intact")
            with target.open("rb"):
                self.assertEqual(self.probe(), 2)
            self.assertEqual(self.probe(), 23)
            self.assertEqual(target.read_bytes(), b"intact")


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1].startswith("fixture_"):
        window(sys.argv[1], sys.argv[2] == "refuse")
    else:
        unittest.main()
