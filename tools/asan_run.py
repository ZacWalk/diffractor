#!/usr/bin/env python3
# Purpose: The two long AddressSanitizer runs made by hand on Windows, never by CI. `read` indexes and views a real
# collection without being able to change it; `write` runs the checks that change files, on files they make themselves.
# Both lower their own integrity level first, which every program they start inherits: Windows then refuses them any
# write outside the run's own folder - the collection, the user's profile and the registry among them. They also take
# from themselves the clipboard, the desktop's settings and the session's end. Neither starts unless it has seen those
# refusals. Run them as `dd asan-read` and `dd asan-write`, which build the programs and find the ASan runtime.

import argparse
import ctypes
import json
import os
import queue
import shutil
import subprocess
import sys
import time
import winreg
from ctypes import wintypes

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from test_mcp_session import Session, text_of  # noqa: E402

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
APP = os.path.join(REPO, "exe", "diffractor64-asan-d.exe")
TESTS = os.path.join(REPO, "exe", "diffractor64-tests-asan-d.exe")
RUNTIME = "clang_rt.asan_dynamic-x86_64.dll"
ASAN = "ERROR: AddressSanitizer"
SUPPRESSIONS = os.path.join(REPO, "tools", "asan-windows.supp")
# A fault ends the session, which starts again after the file it was at; more than this is one fault met repeatedly.
RESTARTS = 25
BUSY_HOURS = 6

kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
advapi32 = ctypes.WinDLL("advapi32", use_last_error=True)
user32 = ctypes.WinDLL("user32", use_last_error=True)
kernel32.GetCurrentProcess.restype = wintypes.HANDLE
kernel32.CreateJobObjectW.restype = wintypes.HANDLE
kernel32.CreateJobObjectW.argtypes = [ctypes.c_void_p, wintypes.LPCWSTR]
kernel32.SetInformationJobObject.argtypes = [wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, wintypes.DWORD]
kernel32.AssignProcessToJobObject.argtypes = [wintypes.HANDLE, wintypes.HANDLE]
kernel32.CreateFileW.restype = wintypes.HANDLE
kernel32.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p, wintypes.DWORD,
                                 wintypes.DWORD, wintypes.HANDLE]
kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
advapi32.OpenProcessToken.argtypes = [wintypes.HANDLE, wintypes.DWORD, ctypes.POINTER(wintypes.HANDLE)]
advapi32.ConvertStringSidToSidW.argtypes = [wintypes.LPCWSTR, ctypes.POINTER(ctypes.c_void_p)]
advapi32.GetLengthSid.argtypes = [ctypes.c_void_p]
advapi32.SetTokenInformation.argtypes = [wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, wintypes.DWORD]
user32.GetClipboardData.restype = wintypes.HANDLE


class SidAndAttributes(ctypes.Structure):
    _fields_ = [("sid", ctypes.c_void_p), ("attributes", wintypes.DWORD)]


def checked(result, what):
    if not result:
        raise OSError(f"{what}: {ctypes.FormatError(ctypes.get_last_error()).strip()}")


def confine(work):
    """Lower this process for good. Only `work`, marked beforehand, can be written from here on."""
    # Marking a folder takes full control of it, which one made under another's inherited rights may lack.
    user = f"{os.environ['USERDOMAIN']}\\{os.environ['USERNAME']}"
    for change in (["/grant", user + ":(OI)(CI)F"], ["/setintegritylevel", "(OI)(CI)L"]):
        done = subprocess.run(["icacls", work] + change, capture_output=True, text=True, check=False)
        if done.returncode != 0:
            raise OSError(f"icacls {' '.join(change)}: {(done.stderr or done.stdout).strip()}")

    # Handles, clipboard read and write, system parameters, display settings, desktops and ending the session.
    limits = wintypes.DWORD(0x1 | 0x2 | 0x4 | 0x8 | 0x10 | 0x40 | 0x80)
    job = kernel32.CreateJobObjectW(None, None)
    checked(job, "a job object")
    checked(kernel32.SetInformationJobObject(job, 4, ctypes.byref(limits), ctypes.sizeof(limits)), "the job's limits")
    # JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE in JOBOBJECT_EXTENDED_LIMIT_INFORMATION: no program outlives the run.
    ending = ctypes.create_string_buffer(144)
    ctypes.memmove(ctypes.byref(ending, 16), ctypes.byref(wintypes.DWORD(0x2000)), 4)
    checked(kernel32.SetInformationJobObject(job, 9, ending, 144), "ending with the job")
    checked(kernel32.AssignProcessToJobObject(job, kernel32.GetCurrentProcess()), "entering the job")

    token, sid = wintypes.HANDLE(), ctypes.c_void_p()
    checked(advapi32.OpenProcessToken(kernel32.GetCurrentProcess(), 0x80 | 0x8, ctypes.byref(token)), "the token")
    checked(advapi32.ConvertStringSidToSidW("S-1-16-4096", ctypes.byref(sid)), "the low integrity level")
    label = SidAndAttributes(sid, 0x20)
    size = ctypes.sizeof(label) + advapi32.GetLengthSid(sid)
    checked(advapi32.SetTokenInformation(token, 25, ctypes.byref(label), size), "lowering the integrity level")

    # A missing DLL ends a program rather than waiting on a dialog nobody sees.
    kernel32.SetErrorMode(0x1 | 0x2 | 0x8000)
    temp = os.path.join(work, "temp")
    os.makedirs(temp)
    os.environ["TEMP"] = os.environ["TMP"] = temp
    # Quoted, for the drive's colon would end the option.
    os.environ["ASAN_OPTIONS"] = f"suppressions='{SUPPRESSIONS}'"


def refuses_write(path, folder):
    """Whether Windows refuses to open what is there for writing. Opening changes nothing."""
    # A folder: add a file, add a folder, delete a child. A file: write, append, write attributes. Both: delete.
    access = 0x10000 | (0x2 | 0x4 | 0x40 if folder else 0x2 | 0x4 | 0x100)
    name = path if path.startswith("\\\\") else "\\\\?\\" + path
    handle = kernel32.CreateFileW(name, access, 0x7, None, 3, 0x02000000, None)
    if handle != wintypes.HANDLE(-1).value:
        kernel32.CloseHandle(handle)
        return False
    return ctypes.get_last_error() == 5


def check_confined():
    for folder in (REPO, os.path.expanduser("~"), os.environ["LOCALAPPDATA"], os.environ["APPDATA"]):
        if not refuses_write(folder, True):
            raise OSError(f"{folder} can still be written")
    try:
        winreg.CloseKey(winreg.OpenKey(winreg.HKEY_CURRENT_USER, "Software", 0, winreg.KEY_WRITE))
        raise OSError("the registry can still be written")
    except PermissionError:
        pass


def manifest(root, probe):
    """Every file and folder under the root: its size, times and attributes. With `probe`, stop at the first that
    could be written."""
    entries, pending = {}, [root]
    while pending:
        folder = pending.pop()
        if probe and not refuses_write(folder, True):
            raise OSError(f"{folder} can still be written: this run reads only what Windows keeps it from changing, "
                          "which leaves out network shares and folders marked for low integrity")
        with os.scandir(folder) as found:
            for entry in found:
                info = entry.stat(follow_symlinks=False)
                is_folder = entry.is_dir(follow_symlinks=False)
                # A folder's size and time are its entries', which are listed themselves.
                entries[entry.path] = (is_folder, 0 if is_folder else info.st_size,
                                       0 if is_folder else info.st_mtime_ns, info.st_birthtime_ns,
                                       info.st_file_attributes)
                if is_folder:
                    # A junction or link leads out of the collection.
                    if not info.st_file_attributes & 0x400:
                        pending.append(entry.path)
                elif probe and not refuses_write(entry.path, False):
                    raise OSError(f"{entry.path} can still be written, or could not be checked")
    return entries


def differences(before, after):
    return ([f"removed: {p}" for p in before.keys() - after.keys()] +
            [f"added: {p}" for p in after.keys() - before.keys()] +
            [f"changed: {p}" for p in before.keys() & after.keys() if before[p] != after[p]])


def fault_in(path):
    """The fault ASan reported in a program's output, in a line."""
    with open(path, encoding="utf-8", errors="replace") as f:
        lines = [line.strip() for line in f]
    found = [line.split(ASAN, 1)[1].lstrip(": ") for line in lines if ASAN in line]
    where = [line for line in lines if line.startswith("SUMMARY: AddressSanitizer")]
    return (where or found or [None])[0]


class Reader:
    """A session that may only read, over the collection, started again when a fault ends it."""

    def __init__(self, work, root):
        self.work, self.root = work, root
        self.session, self.stderr, self.starts = None, None, 0
        self.at, self.findings = "starting", []
        self.viewed = self.failed = 0
        self.busy = []

    def start(self):
        self.starts += 1
        if self.starts > RESTARTS:
            raise RuntimeError(f"stopped after {RESTARTS} sessions ended early")
        self.stderr = os.path.join(self.work, f"stderr-{self.starts}.txt")
        self.session = Session([APP, "-mcp", "-mcp-ui:offscreen", "-profile:" + os.path.join(self.work, "profile"),
                                "-collection:" + self.root], self.stderr)
        self.session.request("initialize", {"protocolVersion": "2025-06-18", "capabilities": {},
                                            "clientInfo": {"name": "asan-read", "version": "1"}}, modern=False)
        status = self.session.call("status")["structuredContent"]
        if [os.path.normcase(p) for p in status["collection"]] != [os.path.normcase(self.root)]:
            raise RuntimeError(f"the session took {status['collection']} as its collection")
        # The window loads the index, and the index starts reading the collection.
        self.session.call("ui_state", timeout=600)

    def find(self, what):
        self.findings.append({"at": self.at, "what": what})
        print(f"  FAULT  {self.at}: {what}", flush=True)

    def recover(self, error):
        """Record why the session stopped answering, and start another over the same profile."""
        process = self.session.process
        try:
            # ASan ends the program once its report is written.
            process.wait(timeout=60)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
            error = f"no answer: {error or 'timed out'}"
        self.find(fault_in(self.stderr) or f"{error} (exit code {process.returncode:#x})")
        self.start()

    def call(self, name, arguments=None, timeout=300):
        return self.session.call(name, arguments, timeout=timeout)

    def settle(self, timeout_s, quiet_s=0.05):
        """Whether everything settled in time, and stayed so for `quiet_s`; `busy` is then what had not.

        A dialog, which nothing here should raise, is recorded and cancelled.
        """
        answer = self.call("wait_until_idle", {"timeout_s": timeout_s, "wait_s": timeout_s + 5,
                                                 "quiet_ms": quiet_s * 1000},
                           timeout=timeout_s + 120).get("structuredContent", {})
        for dialog in answer.get("dialogs", []):
            self.find(f"a dialog: {json.dumps(dialog)[:300]}")
            self.call("dialog_respond", {"cancel": True})
        self.busy = answer.get("busy", [])
        return answer.get("idle", False)

    def wait_out(self, deadline):
        """Wait until everything has settled, up to the deadline or BUSY_HOURS, and return whether it did.

        Hashing the collection's pictures for duplicates starts some time after the scan, and the app is busy until
        it ends, which is hours for a large collection.
        """
        started = reported = time.monotonic()
        while not self.settle(60):
            now = time.monotonic()
            if deadline and now > deadline:
                return False
            if now - started > BUSY_HOURS * 3600:
                self.find(f"still busy after {BUSY_HOURS} hours: {', '.join(self.busy)}")
                return False
            if now - reported > 600:
                reported = now
                print(f"  {now - started:6.0f} s  waiting on {', '.join(self.busy)}", flush=True)
        return True

    def index(self, files):
        """Wait until the collection is read, and return how many files were."""
        started = reported = time.monotonic()
        self.at, idle_answers = "indexing", 0
        while True:
            try:
                idle = self.settle(30, 10)
                facts = self.call("diagnostics")["structuredContent"]["application"]
                scans = facts["counters"]["file_scans"]
                # The first pass can start after the window is first idle, and a collection may hold no media.
                idle_answers += idle
                done = idle and (scans > 0 or idle_answers == 3)
                if done or time.monotonic() - reported > 60:
                    reported = time.monotonic()
                    print(f"  {reported - started:6.0f} s  {scans} of {files} files read, "
                          f"{facts.get('memory_private_mb')} MB  {', '.join(self.busy)}", flush=True)
                if done:
                    return scans
                if idle:
                    time.sleep(1)
            except (AssertionError, queue.Empty, OSError) as e:
                self.recover(str(e))

    def view(self, folders, deadline):
        """Show each folder, then each of its chosen files, so its pixels or first frames are decoded and drawn."""
        started = reported = time.monotonic()
        total = sum(len(names) for _, names in folders)
        for number, (folder, names) in enumerate(folders):
            shown = False
            for name in [None] + names:
                if deadline and time.monotonic() > deadline:
                    print(f"  out of time in folder {number + 1} of {len(folders)}")
                    return number
                self.at = os.path.join(folder, name) if name else folder
                try:
                    if not shown:
                        self.call("navigate", {"to": folder})
                        self.wait_out(deadline)
                        shown = True
                    if name:
                        answer = self.call("select", {"names": [self.at]})
                        # Files Diffractor keeps out of a folder's view, such as sidecars, are read with their photo.
                        if answer.get("isError") or not answer["structuredContent"].get("selected"):
                            self.failed += 1
                            print(f"  not shown: {self.at}", flush=True)
                        elif self.wait_out(deadline):
                            self.viewed += 1
                except (AssertionError, queue.Empty, OSError) as e:
                    self.recover(str(e))
                    shown = False
                if time.monotonic() - reported > 60:
                    reported = time.monotonic()
                    print(f"  {reported - started:6.0f} s  folder {number + 1} of {len(folders)}, "
                          f"{self.viewed} of {total} files viewed", flush=True)
        return len(folders)

    def faces(self, deadline):
        """Wait until every photo has been decoded and searched for faces, and return face search's own account."""
        started = reported = time.monotonic()
        self.at = "looking for faces"
        search = {}
        while True:
            try:
                search = self.call("faces_state")["structuredContent"]["face_search"]
                over = deadline and time.monotonic() > deadline
                if search["settled"] or over or time.monotonic() - reported > 60:
                    reported = time.monotonic()
                    print(f"  {reported - started:6.0f} s  {search['read']} of {search['pictures']} photos read, "
                          f"{search['unreadable']} unreadable", flush=True)
                if search["settled"]:
                    return search
                if over:
                    print("  out of time")
                    return search
                time.sleep(5)
            except (AssertionError, queue.Empty, OSError) as e:
                self.recover(str(e))

    def close(self):
        self.at = "closing"
        try:
            code = self.session.close(timeout=300)
        except subprocess.TimeoutExpired:
            self.session.process.kill()
            code = "none: it did not close"
        fault = fault_in(self.stderr)
        if fault or code != 0:
            self.find(fault or f"exit code {code}")


def sample(entries, root, per_folder):
    """The folders in order, each with up to `per_folder` files of each extension, spread across it; 0 is every file."""
    groups = {root: {}}
    for path, (is_folder, *_) in entries.items():
        if is_folder:
            groups.setdefault(path, {})
        else:
            folder, name = os.path.split(path)
            groups.setdefault(folder, {}).setdefault(os.path.splitext(name)[1].lower(), []).append(name)
    folders = []
    for folder in sorted(groups):
        chosen = []
        for names in groups[folder].values():
            names.sort()
            step = max(1, len(names) / per_folder) if per_folder else 1
            chosen += [names[int(i * step)] for i in range(min(len(names), per_folder or len(names)))]
        folders.append((folder, sorted(chosen)))
    return folders


def read_run(work, arguments):
    root = os.path.realpath(arguments.folder)
    if not os.path.isdir(root):
        raise OSError(f"{root} is not a folder")
    print("Checking that nothing in the collection can be written", flush=True)
    before = manifest(root, True)
    files = sum(not entry[0] for entry in before.values())
    print(f"  refused: every one of {files} files and {len(before) - files + 1} folders", flush=True)

    if arguments.faces:
        os.makedirs(os.path.join(work, "profile"))
        with open(os.path.join(work, "profile", "diffractor.ini"), "w", encoding="utf-16") as f:
            f.write('[faces]\nphotos="1"\n')

    reader = Reader(work, root)
    report = {"root": root, "files": files}
    started = time.monotonic()
    try:
        reader.start()
        print("Indexing", flush=True)
        report["indexed"] = reader.index(files)
        report["index_seconds"] = round(time.monotonic() - started)
        deadline = time.monotonic() + arguments.minutes * 60 if arguments.minutes else None
        if arguments.per_folder >= 0:
            folders = sample(before, root, arguments.per_folder)
            print(f"Viewing {sum(len(n) for _, n in folders)} files in {len(folders)} folders", flush=True)
            report["folders_viewed"], report["folders"] = reader.view(folders, deadline), len(folders)
        if arguments.faces:
            print("Looking for faces in every photo", flush=True)
            report["faces"] = reader.faces(deadline)
        report["counters"] = reader.call("diagnostics")["structuredContent"]["application"].get("counters")
        reader.close()
    except (AssertionError, queue.Empty, OSError, RuntimeError, KeyError) as e:
        reader.find(fault_in(reader.stderr) or f"stopped: {type(e).__name__} {e}")
    finally:
        if reader.session and reader.session.process.poll() is None:
            reader.session.process.kill()
    report |= {"viewed": reader.viewed, "not_viewable": reader.failed, "sessions": reader.starts,
               "seconds": round(time.monotonic() - started), "findings": reader.findings}

    print("Comparing the collection with what it was", flush=True)
    changes = differences(before, manifest(root, False))
    report["changes"] = changes
    for change in changes[:50]:
        print(f"  {change}")
    if changes:
        print("  Windows kept this run from writing there, so something else did")
    return report, bool(reader.findings or changes)


def write_run(work, arguments):
    profile, collection = os.path.join(work, "agent-profile"), os.path.join(work, "agent-collection")
    os.makedirs(collection)
    libdesktop = os.path.join(arguments.libdesktop, "tools")
    python = [sys.executable, "-B"]
    checks = {
        "unit": [TESTS, "/test-temp:" + os.path.join(work, "fixtures")],
        "agent": python + [os.path.join(libdesktop, "agent_smoke.py"), APP, "--arg=-profile:" + profile,
                           "--arg=-collection:" + collection],
        "agent-session": python + [os.path.join(REPO, "tools", "test_mcp_session.py"), APP, libdesktop],
        "sweep": python + [os.path.join(REPO, "tools", "sweep_mcp.py"), APP,
                           "--report", os.path.join(work, "sweep.json")],
    }
    report, failed = {}, False
    for name, command in checks.items():
        if arguments.only and name not in arguments.only:
            continue
        print(f"{name} ...", flush=True)
        log, started = os.path.join(work, f"{name}.txt"), time.monotonic()
        with open(log, "w", encoding="utf-8") as output:
            try:
                # The unit suite writes a report to its current folder, which must be one it may write to.
                code = subprocess.run(command, cwd=work if name == "unit" else REPO, stdin=subprocess.DEVNULL,
                                      stdout=output, stderr=output, timeout=arguments.minutes * 60 or None).returncode
            except subprocess.TimeoutExpired:
                code = "timed out"
        fault = fault_in(log)
        seconds = round(time.monotonic() - started)
        report[name] = {"code": code, "seconds": seconds, "fault": fault, "log": log}
        failed |= code != 0 or fault is not None
        print(f"  {'passed' if code == 0 and not fault else 'FAILED'} in {seconds} s  {fault or ''}", flush=True)
        if code != 0 or fault:
            print(f"  exit code {code}; {log}")
    return report, failed


def main():
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    parser = argparse.ArgumentParser(description="The AddressSanitizer runs made by hand.")
    modes = parser.add_subparsers(dest="mode", required=True)
    read = modes.add_parser("read", help="Index and view a real collection, unable to change it")
    read.add_argument("folder", help="The collection: one folder, on a local disk")
    read.add_argument("--per-folder", type=int, default=1,
                      help="View this many files of each type in each folder: 0 is every file, -1 none (default 1)")
    read.add_argument("--faces", action="store_true", help="Also look for faces, which decodes every photo")
    read.add_argument("--minutes", type=int, default=0, help="Stop this long after indexing (default: no limit)")
    write = modes.add_parser("write", help="Run the checks that change files, on files of their own")
    write.add_argument("--only", action="append", choices=("unit", "agent", "agent-session", "sweep"),
                       help="Only this check; repeatable")
    write.add_argument("--libdesktop", default=os.path.join(REPO, "..", "libdesktop"), help="libdesktop's checkout")
    write.add_argument("--minutes", type=int, default=240, help="The longest each check may take (default 240)")
    arguments = parser.parse_args()

    for program in (APP, TESTS):
        if not os.path.isfile(program):
            sys.exit(f"{program} is not built: run this as dd asan-{arguments.mode}")
    if not any(os.path.isfile(os.path.join(folder, RUNTIME)) for folder in os.environ["PATH"].split(os.pathsep)):
        sys.exit(f"The ASan runtime is not on PATH: run this as dd asan-{arguments.mode}")

    work = os.path.join(REPO, "tmp", f"asan-{arguments.mode}")
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work)
    try:
        confine(work)
        check_confined()
        report, failed = (read_run if arguments.mode == "read" else write_run)(work, arguments)
    except OSError as e:
        sys.exit(f"Not run: {e}")
    with open(os.path.join(work, "report.json"), "w", encoding="utf-8") as f:
        json.dump(report, f, indent=1)
    print(json.dumps({k: v for k, v in report.items() if k not in ("changes", "counters")}, indent=1))
    print(f"{'FAILED' if failed else 'Passed'}: {work}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
