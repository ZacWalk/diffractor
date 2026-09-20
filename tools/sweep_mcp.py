#!/usr/bin/env python3
# Purpose: Sweeps the controls and named menu commands exposed by an offscreen agent session (-mcp), on a disposable
# collection and profile. It returns to the current view and selection between actions. After each it checks that the process
# lives, its answer is no error, the window settles, the log shows no new error, and a dialog or menu that opened is
# described, then cancelled; the window must still draw. Ends with what coverage says was exercised and what was not,
# and why. Where a build has fetched libfacedetection's sample portrait, the collection holds it and face search is on,
# so the Faces view is swept with a face in it. docs/testing.md describes it; give it the program's path.

import argparse
import glob
import json
import math
import os
import queue
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import wave
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from test_mcp_session import Session, taken, text_of, write_png  # noqa: E402

# What acts outside the window - on the user's clipboard, desktop, folders, drives or other programs, or the network -
# is not pressed, and the report says so.
OUTSIDE = {
    "browse_open_containingfolder": "opens the system's file browser",
    "browse_open_in_file_browser": "opens the system's file browser",
    "browse_open_googlemap": "opens a web browser",
    "view_help": "opens a web browser",
    "options_help": "opens a web browser",
    "print": "prints through the system",
    "import_run": "copies into the user's Pictures folder",
    "tool_burn": "burns a disc through the system",
    "tool_desktop_background": "sets the user's desktop background",
    "tool_eject": "ejects a drive",
    "tool_file_properties": "shows the system's properties sheet",
    "tool_open_with": "opens another program",
    "tool_share": "opens the system's share sheet",
    "tool_scan": "works a scanner through the system",
    "edit_copy": "writes the user's clipboard",
    "edit_cut": "writes the user's clipboard",
    "edit_paste": "reads the user's clipboard",
    "edit_copy_item_path": "writes the user's clipboard",
    "tool_delete": "sends files to the user's Recycle Bin or Trash",
    "face_delete": "sends files to the user's Recycle Bin or Trash",
    "info_check_for_updates": "reaches the network",
    "info_new_version": "installs another version",
    "tool_send": "opens a mail program",
    "options_save": "may apply settings outside the fixture",
    "sync_run": "uses source and destination paths not set by the sweep",
    "tool_copy_to_folder": "uses a destination path not set by the sweep",
    "tool_move_to_folder": "uses a destination path not set by the sweep",
    "tool_movie_render": "uses an output path not set by the sweep",
    "tool_movie_save": "uses an output path not set by the sweep",
    "face_export": "uses an output path not set by the sweep",
    "face_import": "uses an input path not set by the sweep",
    "exit": "ends the session",
}

# Pressed once, at the end, as they change the window itself: its size, or the language every label is in. Restore is
# offered to a maximized window alone, as its caption button is, so a minimized one is maximized and then restored.
WINDOW = ["view_minimize", "view_maximize", "view_restore"]
LANGUAGE_MENU = "menu_language"
# The window's own options - its filters, grouping, sorting, display and playback, and an item held to compare with
# the next - which persist from one state to the next: each is put back as it was when the sweep began, as each state
# is entered again.
OPTIONS = ("filter_", "group_", "sort_", "option_", "playback_", "view_zoom_", "view_show_sidebar", "large_font",
           "show_raw_preview", "verbose_metadata", "repeat_toggle", "view_favorite_tags", "pin_item")

# Log lines that name an error, less what is known to be no fault: the external tools' scan meeting folders it may
# not read.
ERROR_LINE = re.compile(r"\b(error|exception|assert(ion)?|failed|crash(ed)?)\b", re.IGNORECASE)
BENIGN_LINE = re.compile(r"access is denied|scan_tools|cannot open folder", re.IGNORECASE)

PHOTO = "beach.png"
# A photograph with a face in it, so the Faces view has one to work on.
FACE = "portrait.jpg"
# The status bar's filter box: what it holds filters every state after, as an option does, so it is emptied.
FILTER_BOX = "status/edit/filter"
# These alter which item the next state can select or show, even where their controls disappear.
RESTORE_TOGGLES = {"filter_photos", "filter_videos", "filter_audio", "pin_item"}
# A view holding work not yet saved - a movie - asks before it closes; the sweep leaves it without saving.
LEAVE_UNSAVED = re.compile(r"without saving|don.t save|discard", re.IGNORECASE)


def write_wav(path, seconds=2.0, rate=22050):
    """A tune for the collection: a falling tone, made with the standard library alone."""
    with wave.open(path, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        frames = bytearray()
        for i in range(int(seconds * rate)):
            frequency = 660 - 220 * i / (seconds * rate)
            frames += struct.pack("<h", int(8000 * math.sin(2 * math.pi * frequency * i / rate)))
        w.writeframes(bytes(frames))


def face_portrait():
    """libfacedetection's sample portrait, from a build tree the archive was fetched into: this repository keeps no
    pictures of people. None where no build has fetched it."""
    repo = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    assets = os.path.join("_deps", "facedetection-src", "mobile", "Android", "FaceDetection", "app", "src", "main",
                          "assets", "test.jpg")
    for tree in ("build", "tmp"):
        found = sorted(glob.glob(os.path.join(repo, tree, "*", assets)))
        if found:
            return found[0]
    return None


def make_collection(root):
    collection = os.path.join(root, "collection")
    trip = os.path.join(collection, "trip")
    os.makedirs(trip)
    # Large enough to show in a small screenshot at its own size, full screen on a large display.
    write_png(os.path.join(collection, PHOTO), 640, 480)
    write_png(os.path.join(collection, "pompei.png"), xmp=taken("2019-07-03T10:00:00", 40.75, 14.48))
    write_png(os.path.join(collection, "walk.png"), xmp=taken("2019-07-03T10:05:00"))
    write_png(os.path.join(trip, "hill.png"), 48, 32, xmp=taken("2020-05-01T09:00:00"))
    write_png(os.path.join(trip, "lake.png"), 40, 30)
    portrait = face_portrait()
    if portrait:
        shutil.copy(portrait, os.path.join(collection, FACE))
    else:
        print("  NOTE  no build has fetched libfacedetection's sample portrait: the Faces view is swept empty")
    write_wav(os.path.join(collection, "tune.wav"))
    with open(os.path.join(collection, "notes.md"), "w", encoding="utf-8") as f:
        f.write("# Notes\n\nA *document* with a [link](https://example.com) and a list:\n\n- one\n- two\n")
    with open(os.path.join(collection, "data.csv"), "w", encoding="utf-8") as f:
        f.write("name,count\nbeach,3\nhill,5\n")
    return collection


def png_pixels(data):
    """An 8-bit RGB or RGBA PNG's pixels, decoded without an imaging library: (width, height, channels, rows)."""
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        return None
    pos, idat, width, height, kind = 8, b"", 0, 0, 0
    while pos + 8 <= len(data):
        (length,) = struct.unpack(">I", data[pos:pos + 4])
        tag, body = data[pos + 4:pos + 8], data[pos + 8:pos + 8 + length]
        if tag == b"IHDR":
            width, height, depth, kind = struct.unpack(">IIBB", body[:10])
            if depth != 8 or kind not in (2, 6) or body[12] != 0:
                return None
        elif tag == b"IDAT":
            idat += body
        pos += 12 + length
    channels = 3 if kind == 2 else 4
    raw, stride = zlib.decompress(idat), width * channels
    rows, previous = [], bytearray(stride)
    for y in range(height):
        start = y * (stride + 1)
        kind_of_filter, line = raw[start], bytearray(raw[start + 1:start + 1 + stride])
        for i in range(stride):
            left = line[i - channels] if i >= channels else 0
            up = previous[i]
            up_left = previous[i - channels] if i >= channels else 0
            if kind_of_filter == 1:
                line[i] = (line[i] + left) & 255
            elif kind_of_filter == 2:
                line[i] = (line[i] + up) & 255
            elif kind_of_filter == 3:
                line[i] = (line[i] + (left + up) // 2) & 255
            elif kind_of_filter == 4:
                p = left + up - up_left
                pa, pb, pc = abs(p - left), abs(p - up), abs(p - up_left)
                line[i] = (line[i] + (left if pa <= pb and pa <= pc else up if pb <= pc else up_left)) & 255
        rows.append(bytes(line))
        previous = line
    return width, height, channels, rows


def colours_in(data):
    """How many colours a screenshot shows: one or two is a window that draws nothing."""
    decoded = png_pixels(data)
    if not decoded:
        return -1
    _, _, channels, rows = decoded
    seen = set()
    for row in rows:
        for x in range(0, len(row), channels * 3):
            seen.add(row[x:x + 3])
            if len(seen) > 16:
                return len(seen)
    return len(seen)


class Sweep:
    def __init__(self, exe, root, collection, verbose, all_parts=False):
        self.exe, self.root, self.collection, self.verbose = exe, root, collection, verbose
        self.all_parts = all_parts
        self.session = None
        self.log = []
        self.findings = []
        self.actions = 0
        self.visited = []
        self.skipped = {}
        self.pressed = set()
        self.started = time.monotonic()
        self.restarts = 0
        self.state = None
        self.options = None

    # ------------------------------------------------------------------ the session

    def start(self):
        stderr = os.path.join(self.root, f"stderr-{self.restarts}.txt")
        self.session = Session([self.exe, "-mcp", "-mcp-ui:offscreen", "-mcp-allow:write,capture",
                                f"-profile:{os.path.join(self.root, 'profile')}", f"-collection:{self.collection}"],
                               stderr)
        self.session.request("initialize", {"protocolVersion": "2025-06-18", "capabilities": {},
                                            "clientInfo": {"name": "sweep", "version": "1"}}, modern=False)
        offered = {t["name"] for t in self.session.request("tools/list").get("result", {}).get("tools", [])}
        required = {"navigate", "select", "ui_state", "ui_controls", "ui_act", "ui_input", "command_run",
                    "menu_respond", "dialog_respond", "wait_until_idle", "screenshot", "log_read", "window", "coverage"}
        if required - offered:
            raise AssertionError(f"required MCP tools are missing: {', '.join(sorted(required - offered))}")
        self.call("window", {"width": 1280, "height": 800})
        self.call("wait_until_idle", {"timeout_s": 120, "wait_s": 125}, timeout=150)
        self.turn_on_faces()
        self.log = self.log_lines()

    def alive(self):
        return self.session and self.session.process.poll() is None

    def turn_on_faces(self):
        """Face search on for photos, and the portrait read, where the collection holds it. Once for the profile: a
        restarted session keeps it, and the check pressed again would turn it off."""
        if not os.path.exists(os.path.join(self.collection, FACE)):
            return
        shown = self.call("faces_state").get("structuredContent", {})
        if shown.get("face_search", {}).get("enabled"):
            return
        for tool, args in (
            ("navigate", {"to": self.collection}),
            ("command_run", {"command": "faces"}),
            ("ui_act", {"id": "panel/check/Scan for faces in photos", "action": "press"}),
            ("dialog_respond", {"button": "Scan for faces"}),
        ):
            result = self.call(tool, args)
            if result.get("isError"):
                self.find("setup", f"{tool} while enabling face search", text_of(result)[:300])
                return
        answer = self.call("faces_state", {"wait_s": 180}, timeout=210)
        if not answer.get("structuredContent", {}).get("face_search", {}).get("faces"):
            self.find("setup", "face search found no face in the portrait", text_of(answer)[:300])

    def restart(self, why):
        self.restarts += 1
        self.find("session", why)
        try:
            self.session.process.kill()
        except OSError:
            pass
        self.start()
        if self.state:
            self.enter(self.state)

    def call(self, name, arguments=None, timeout=120):
        return self.session.call(name, arguments or {}, timeout=timeout)

    def find(self, kind, what, detail=""):
        finding = {"state": self.state[0] if self.state else "", "kind": kind, "what": what, "detail": detail}
        self.findings.append(finding)
        print(f"  FINDING [{finding['state']}] {kind}: {what}{(' - ' + detail) if detail else ''}", flush=True)

    # ------------------------------------------------------------------ states

    def states(self):
        def view_of(name):
            return [("navigate", {"to": self.collection}), ("select", {"names": [name]}),
                    ("command_run", {"command": "view_fullscreen"})]

        items = [("navigate", {"to": self.collection})]
        tasks = ["tool_sync", "tool_import", "tool_locate", "tool_tag", "tool_rename", "tool_convert",
                 "tool_edit_metadata", "tool_adjust_date", "tool_edit", "tool_movie", "options"]
        return ([("items, nothing selected", items + [("select", {"none": True})]),
                 ("items, a photo selected", items + [("select", {"names": [PHOTO]})]),
                 ("items, all selected", items + [("select", {"all": True})]),
                 ("a photo shown", view_of(PHOTO)),
                 ("a tune shown", view_of("tune.wav")),
                 ("a document shown", view_of("notes.md")),
                 ("the Explore view", items + [("command_run", {"command": "explore"})]),
                 ("the Faces view", items + [("command_run", {"command": "faces"})])] +
                [(f"the {t} task", items + [("select", {"names": [PHOTO]}), ("command_run", {"command": t})])
                 for t in tasks])

    def close_modal(self):
        """Cancels whatever dialog or menu is open, describing it first."""
        for _ in range(6):
            shown = self.call("ui_state").get("structuredContent", {})
            if shown.get("menu"):
                self.call("menu_respond", {"cancel": True})
            elif shown.get("dialogs"):
                self.call("dialog_respond", {"cancel": True})
            else:
                return shown
        return self.call("ui_state").get("structuredContent", {})

    def signature(self, shown):
        return (shown.get("view"), shown.get("search"), shown.get("selected"), shown.get("full_screen"),
                tuple(shown.get("selection") or []))

    def checked_options(self):
        return {c["command"]: c["checked"] for c in self.controls()
                if c.get("command", "").startswith(OPTIONS) and c.get("command") != "playback_menu" and
                c.get("enabled") and "checked" in c}

    def changed_options(self):
        """The options not as the sweep began, of those listed now: a state that hides one - Edit hides the sidebar's -
        has it neither listed nor run, so it is left as it is."""
        now = self.checked_options()
        return {name: now[name] for name, was in self.options.items() if name in now and now[name] != was}

    def restore_options(self):
        """Puts the window's options back as they were when the sweep began: those it had on first, which turns off
        the others of a choice, then any still on that it did not have."""
        if self.options is None:
            self.options = self.checked_options()
            return
        for wanted in (True, False):
            for name in self.changed_options():
                if self.options[name] == wanted:
                    self.call("command_run", {"command": name})
                    self.close_modal()
        # One no command puts back - a choice none of whose options was on - is taken as it is now.
        self.options.update(self.changed_options())

    def filtering(self):
        """Whether the filter box holds anything - typed there, or set by a button that filters."""
        box = next((c for c in self.controls("status") if c["id"] == FILTER_BOX), None)
        return bool(box and box.get("text"))

    def empty_filter(self):
        if self.filtering():
            for key in ("ctrl+a", "delete"):
                self.call("ui_act", {"id": FILTER_BOX, "action": "key", "key": key})
            self.close_modal()

    def enter(self, state):
        self.state = state
        self.close_modal()
        # Out of a view first, back to Items, as a user leaves one.
        for _ in range(3):
            shown = self.call("ui_state").get("structuredContent", {})
            if shown.get("full_screen"):
                self.call("command_run", {"command": "view_fullscreen"})
            elif shown.get("view") not in ("items", None):
                self.leave_unsaved(self.call("command_run", {"command": "view_close"}))
            else:
                break
            self.close_modal()
        self.restore_options()
        self.empty_filter()
        for i, (tool, arguments) in enumerate(state[1]):
            if tool == "select":
                self.call("wait_until_idle", {"timeout_s": 30})
            answer = self.call(tool, arguments)
            if answer.get("isError"):
                self.find("setup", f"{tool} {json.dumps(arguments)}", text_of(answer)[:300])
            # Some tasks (such as Rename) are dialogs: keep the last one open for the control sweep.
            if i + 1 < len(state[1]):
                self.close_modal()
        idle = self.call("wait_until_idle", {"timeout_s": 30}).get("structuredContent", {})
        if not idle.get("idle") and not idle.get("dialogs") and not idle.get("menu"):
            self.find("setup", "the state did not settle", ", ".join(idle.get("busy", [])))
        shown = self.call("ui_state").get("structuredContent", {})
        # What the state selects must be all that is selected: something left over - an item held to compare - would
        # show something else.
        named = [arguments["names"] for tool, arguments in state[1] if tool == "select" and "names" in arguments]
        selected = sorted(os.path.basename(path) for path in shown.get("selection") or [])
        if named and selected != sorted(named[-1]):
            self.find("setup", "the selection is not what the state selects", ", ".join(selected))
        self.home = self.signature(shown)
        self.home_dialogs = shown.get("dialogs", [])

    def back_home(self):
        shown = self.call("ui_state").get("structuredContent", {})
        if shown.get("dialogs") and shown["dialogs"] == self.home_dialogs:
            return
        shown = self.close_modal()
        if self.signature(shown) != self.home or (self.options and self.changed_options()) or self.filtering():
            self.enter(self.state)
        elif self.home_dialogs:
            self.enter(self.state)

    def leave_unsaved(self, answer):
        """Answers a view's question as it closes with what leaves without saving, where it asks one."""
        for dialog in (answer.get("structuredContent") or {}).get("dialogs") or []:
            for button in dialog.get("buttons", []):
                if LEAVE_UNSAVED.search(button):
                    self.call("dialog_respond", {"button": button})
                    return

    # ------------------------------------------------------------------ one action, and what it left

    def log_lines(self):
        text = text_of(self.call("log_read", {"lines": 100}))
        return [] if text == "the log is empty" else text.splitlines()

    def act(self, what, tool, arguments):
        """Does one thing, then checks the window: alive, settled, nothing new logged as an error, a dialog or menu
        described and closed."""
        self.actions += 1
        if self.verbose:
            print(f"    {self.actions:5} {time.monotonic() - self.started:7.1f}s {what}", flush=True)
        try:
            answer = self.call(tool, arguments, timeout=120)
        except (AssertionError, queue.Empty) as e:
            if not self.alive():
                self.restart(f"the process ended after {what}: {e}")
                return None
            self.find("hang", what, str(e))
            self.restart(f"no answer after {what}")
            return None

        if answer.get("isError"):
            self.find("error", what, text_of(answer)[:400])

        structured = answer.get("structuredContent", {}) or {}
        if structured.get("state") == "waiting_for_dialog" or structured.get("opened"):
            dialogs = structured.get("dialogs") or []
            titles = [d.get("title", "") for d in dialogs] if isinstance(dialogs, list) else []
            if titles and self.verbose:
                print(f"          opened {', '.join(titles)}", flush=True)

        if not self.alive():
            self.restart(f"the process ended after {what}")
            return None

        idle = self.call("wait_until_idle", {"timeout_s": 30, "quiet_ms": 200}, timeout=60).get("structuredContent", {})
        if not idle.get("idle"):
            shown = self.call("ui_state").get("structuredContent", {})
            if not shown.get("dialogs") and not shown.get("menu"):
                self.find("busy", what, ", ".join(idle.get("busy", [])))

        latest = self.log_lines()
        overlap = next((n for n in range(min(len(self.log), len(latest)), 0, -1) if self.log[-n:] == latest[:n]), 0)
        lines, self.log = latest[overlap:], latest
        errors = [line for line in lines
                  if ERROR_LINE.search(line) and not BENIGN_LINE.search(line)]
        if errors:
            self.find("log", what, " | ".join(errors[:5])[:600])
        return answer

    def check_draws(self):
        picture = self.call("screenshot", {"settle_s": 0.2})
        images = [c for c in picture.get("content", []) if c.get("type") == "image"]
        if not images:
            self.find("screenshot", "no picture", text_of(picture)[:200])
            return
        import base64
        colours = colours_in(base64.b64decode(images[0]["data"]))
        if 0 <= colours <= 2:
            self.find("screenshot", "the window draws nothing", f"{colours} colours")

    # ------------------------------------------------------------------ what is pressed

    def controls(self, scope=None):
        arguments = {"limit": 5000}
        if scope:
            arguments["scope"] = scope
        return self.call("ui_controls", arguments).get("structuredContent", {}).get("controls", [])

    def outside(self, control):
        command = control.get("command", "")
        key = command or control["id"]
        if command in WINDOW or command == LANGUAGE_MENU:
            self.skipped[key] = "handled separately" if command in WINDOW else "changes the language of every label"
            return True
        if command in OUTSIDE:
            self.skipped[command] = OUTSIDE[command]
            return True
        if control.get("label", "").casefold() == "copy to clipboard":
            self.skipped[key] = "writes the user's clipboard"
            return True
        if control.get("scope") in ("dialog", "popup"):
            self.skipped[key] = "dialog controls are left to dialog_respond; the sweep cancels rather than confirms"
            return True
        if control.get("scope") == "sidebar" and control.get("label") == "sidebar_drive_element":
            self.skipped[key] = "browses a host drive outside the fixture"
            return True
        if not command and (control.get("kind") == "link" or
                            (not control.get("label") and control.get("kind") != "slider")):
            self.skipped[key] = "unidentified action or link target"
            return True
        return False

    def sampled(self, controls):
        """Of the parts one element shows many of - a calendar's months - the first, the middle and the last."""
        if self.all_parts:
            return controls
        groups = {}
        for c in controls:
            named = re.match(r"^(.*) (\d+)$", c["label"]) if c["kind"] == "part" else None
            if named:
                groups.setdefault((c["scope"], named.group(1)), []).append(c["id"])
        grouped = {i for ids in groups.values() for i in ids}
        kept = {i for ids in groups.values() for i in (ids[0], ids[len(ids) // 2], ids[-1])}
        return [c for c in controls if c["id"] in kept or c["id"] not in grouped]

    def press_controls(self):
        listed = self.controls()
        for control in self.sampled(listed):
            key = control["id"]
            if (control["scope"] == "menu" or self.is_menu(control.get("command", "")) or
                    not control.get("enabled") or key in self.pressed or
                    self.outside(control)):
                continue
            if sum(c["id"] == key for c in listed) != 1:
                self.skipped[key] = "multiple controls have the same ID"
                continue
            current = [c for c in self.controls() if c["id"] == key]
            if not current:
                self.back_home()
                current = [c for c in self.controls() if c["id"] == key]
            if len(current) > 1:
                self.skipped[key] = "multiple controls have the same ID"
            if len(current) != 1:
                continue
            control = current[0]
            if not control.get("enabled") or self.outside(control):
                continue
            self.pressed.add(key)
            kind = control["kind"]
            if kind == "edit":
                self.act(f"type into {key}", "ui_act", {"id": key, "action": "type", "text": "sweep"})
            elif kind == "slider":
                self.act(f"set {key}", "ui_act", {"id": key, "action": "set_value", "value": 0.5})
            elif kind == "check":
                self.act(f"toggle {key}", "ui_act", {"id": key, "action": "toggle"})
            elif kind == "combo":
                self.act(f"open {key}", "ui_act", {"id": key, "action": "key", "key": "down"})
            else:
                answer = self.act(f"press {key}", "ui_act", {"id": key})
                # The selection panel's pin is a local action, not a command-bound button.
                command = "pin_item" if key == "view/button/Pin or hold item" else control.get("command")
                self.restore_toggle(command, answer)
            self.back_home()

    def restore_toggle(self, command, answer):
        if command in RESTORE_TOGGLES and answer and not answer.get("isError"):
            self.act(f"restore {command}", "command_run", {"command": command})

    @staticmethod
    def is_menu(command):
        return command.startswith("menu_") or command == "playback_menu"

    def menu_rows(self):
        shown = self.call("ui_state").get("structuredContent", {})
        return [r for level in (shown.get("menu") or {}).get("levels", []) for r in level.get("rows", [])]

    def press_menu(self, name, open_menu):
        open_menu()
        rows = self.menu_rows()
        self.back_home()
        for row in rows:
            command = row.get("command")
            key = f"{name}: {command or row['text']}"
            if not command or self.is_menu(command):
                self.skipped[key] = "unnamed action or submenu row is not swept directly"
                continue
            if not row.get("enabled") or self.outside({"command": command, "id": key}):
                continue
            if key in self.pressed:
                continue
            open_menu()
            if any(r.get("command") == command and r.get("enabled") for r in self.menu_rows()):
                self.pressed.add(key)
                answer = self.act(f"choose {key}", "menu_respond", {"command": command})
                self.restore_toggle(command, answer)
            else:
                self.skipped[key] = "no longer offered after another action changed the view"
            self.back_home()

    def run_commands(self):
        for control in self.controls():
            name = control.get("command")
            key = f"run {name}"
            if not name or not control.get("enabled") or key in self.pressed or self.outside(control):
                continue
            current = next((c for c in self.controls()
                            if c["id"] == control["id"] and c.get("command") == name and c.get("enabled")), None)
            if current is None:
                self.skipped[name] = "no longer offered after another action changed the view"
                continue
            self.pressed.add(key)
            if self.is_menu(name):
                self.press_menu(name, lambda: self.call("ui_act", {"id": current["id"]}))
            else:
                answer = self.act(key, "command_run", {"command": name})
                self.restore_toggle(name, answer)
                self.back_home()

    def context_menus(self):
        shown = self.call("ui_state").get("structuredContent", {})
        if shown.get("view") != "items" or shown.get("dialogs") or [
                os.path.basename(path) for path in shown.get("selection", [])] != [PHOTO]:
            return
        key = "context menu on the fixture photo"
        if key not in self.pressed:
            self.pressed.add(key)
            self.press_menu(key, lambda: self.call("ui_input", {"steps": f"point tile '{PHOTO}'\nright-click"}))

    # ------------------------------------------------------------------ the whole of it

    def run(self, only, quick):
        self.start()
        for state in self.states():
            if only and not any(o.lower() in state[0].lower() for o in only):
                continue
            print(f"State: {state[0]}", flush=True)
            self.enter(state)
            self.check_draws()
            self.run_commands()
            self.context_menus()
            if not quick:
                self.press_controls()
            self.check_draws()
            self.visited.append(state[0])

        self.state = ("the window", [])
        for name in WINDOW:
            self.act(f"run {name}", "command_run", {"command": name})
        self.call("window", {"width": 1280, "height": 800})

        coverage = self.call("coverage")
        code = self.session.close(timeout=60)
        if code != 0:
            self.find("session", f"the end of input ended the session with {code}")
        return coverage


def main():
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    parser = argparse.ArgumentParser(description="Presses every button Diffractor offers, and says what it found.")
    parser.add_argument("exe", help="The program: exe\\diffractor64.exe, or a Debug build")
    parser.add_argument("--state", action="append", help="Only the states whose name has this; repeatable")
    parser.add_argument("--quick", action="store_true", help="Commands and menus only, not every control")
    parser.add_argument("--all-parts", action="store_true",
                        help="Every part of an element that shows many - each of a calendar's months - not a sample")
    parser.add_argument("--report", help="Where to write the report as JSON")
    parser.add_argument("--keep", action="store_true", help="Keep the collection, profile and stderr made")
    parser.add_argument("--verbose", action="store_true", help="Name each action as it is done")
    arguments = parser.parse_args()

    root = tempfile.mkdtemp(prefix="df-sweep-")
    sweep = Sweep(os.path.abspath(arguments.exe), root, make_collection(root), arguments.verbose, arguments.all_parts)
    coverage = {}
    try:
        coverage = sweep.run(arguments.state, arguments.quick)
    except (AssertionError, queue.Empty, OSError, subprocess.SubprocessError) as e:
        sweep.find("sweep", "stopped", str(e))
    finally:
        if sweep.session and sweep.alive():
            sweep.session.process.kill()

    structured = coverage.get("structuredContent", {}) if coverage else {}
    commands = structured.get("commands", {})
    controls = structured.get("controls", {})
    report = {"actions": sweep.actions, "restarts": sweep.restarts, "seconds": round(time.monotonic() - sweep.started),
              "states": sweep.visited, "findings": sweep.findings, "not_pressed": sweep.skipped,
              "coverage": structured}
    if arguments.report:
        with open(arguments.report, "w", encoding="utf-8") as f:
            json.dump(report, f, indent=1)

    print(f"\nSweep: {len(sweep.visited)} states, {sweep.actions} actions in {report['seconds']} s, {sweep.restarts} restarts, "
          f"{len(sweep.findings)} findings")
    if structured:
        print(f"MCP coverage (last session): {len(commands.get('run', []))} distinct command_run calls by name; "
              f"{controls.get('used', 0)} successful ui_act calls")
    if sweep.skipped:
        by_reason = {}
        for name, why in sweep.skipped.items():
            by_reason.setdefault(why, []).append(name)
        for why, names in sorted(by_reason.items()):
            print(f"Not pressed ({why}): " + ", ".join(sorted(names)))
    for finding in sweep.findings:
        print(f"  [{finding['state']}] {finding['kind']}: {finding['what']} {finding['detail']}".rstrip())

    if not arguments.keep:
        shutil.rmtree(root, ignore_errors=True)
    else:
        print(f"Kept {root}")
    return 1 if sweep.findings else 0


if __name__ == "__main__":
    sys.exit(main())
