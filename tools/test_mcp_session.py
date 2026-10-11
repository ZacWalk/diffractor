#!/usr/bin/env python3
# Purpose: Drives an agent session (-mcp) end to end over its pipes, as an MCP client does: the handshake each era of
# client uses, the tool list and what the session withholds, a Movie project checked without a window, the window made
# out of sight by the first tool that needs it, the index searched, the window's controls listed and a menu opened, read
# and cancelled, a screenshot and the paints diagnostics counts, task panels filled in and reviewed - fields a check box
# shows or enables among them - a place suggested from the photo taken nearest in time and proposed by Locate, a tool's
# argument refused, and the end of input ending the session. A second session, which may write, types a search into the
# address box as a user does, waits while a large photo is read and decoded, reads back a file Convert has just written,
# imports a folder twice, taking nothing the second time, and meets the prompt Windows shows when Delete finds a file
# held open: listed with the dialogs, ending a wait, and cancelled. A third, over libfacedetection's sample photographs
# where a build has fetched them, turns face search on for photos and then videos, names faces, confirms one suggestion
# and rejects another, hides a face and shows it again, joins two people and separates them, saves the face book to a
# file, and reads the saved book into a fourth with a profile of its own, over the same photos renamed and copied. One
# in a French profile imports a folder without making its window, naming the folders it makes in French. dd test runs
# it against the program it built; give the program's path to run it by hand.

import base64
import glob
import json
import os
import queue
import shutil
import struct
import subprocess
import sys
import wave
import tempfile
import threading
import time
import traceback
import zlib
from xml.sax.saxutils import escape

MODERN = "2026-07-28"
LEGACY = "2025-06-18"


def png_chunk(kind, data):
    body = kind + data
    return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)


def write_png(path, width=32, height=24, xmp=None, colour=None, exif_xmp=None):
    """A small picture for the collection to hold, made without an imaging library, with an XMP packet if given."""
    rows = (b"\x00" + bytes(colour) * width) * height if colour is not None else b"".join(
        b"\x00" + b"".join(bytes((x * 8 % 256, y * 10 % 256, 128)) for x in range(width)) for y in range(height))
    header = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    metadata = png_chunk(b"iTXt", b"XML:com.adobe.xmp\x00\x00\x00\x00\x00" + xmp.encode("utf-8")) if xmp else b""
    if exif_xmp:
        packet = exif_xmp.encode("utf-8")
        tiff = b"II" + struct.pack("<HIHHHII", 42, 8, 1, 700, 1, len(packet), 26) + struct.pack("<I", 0)
        metadata += png_chunk(b"eXIf", tiff + packet)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + png_chunk(b"IHDR", header) + metadata +
                png_chunk(b"IDAT", zlib.compress(rows)) + png_chunk(b"IEND", b""))


def write_large_png(path, width, height, colour):
    """Keep the fixture small on disk, but large enough to exercise asynchronous display decoding."""
    row = bytes(colour) * width
    same = b"\x02" + bytes(len(row))
    compressor = zlib.compressobj()
    data = [compressor.compress(b"\x00" + row)]
    data += [compressor.compress(same) for _ in range(height - 1)]
    data.append(compressor.flush())
    header = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + png_chunk(b"IHDR", header) + png_chunk(b"IDAT", b"".join(data)) +
                png_chunk(b"IEND", b""))


def taken(when, latitude=None, longitude=None, place=None):
    """An XMP packet saying when a picture was taken, and where if given, as degrees and minutes."""
    where = ""
    if latitude is not None:
        def degrees(value, positive, negative):
            minutes = abs(value) * 60
            return f"{int(minutes // 60)},{minutes % 60:.4f}{positive if value >= 0 else negative}"
        where = (f' exif:GPSLatitude="{degrees(latitude, "N", "S")}"'
                 f' exif:GPSLongitude="{degrees(longitude, "E", "W")}"')
    if place is not None:
        city, state, country = place
        where += (f' xmlns:photoshop="http://ns.adobe.com/photoshop/1.0/" photoshop:City="{city}"'
                  f' photoshop:State="{state}" photoshop:Country="{country}"')
    return ('<x:xmpmeta xmlns:x="adobe:ns:meta/"><rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">'
            f'<rdf:Description rdf:about="" xmlns:exif="http://ns.adobe.com/exif/1.0/" '
            f'exif:DateTimeOriginal="{when}"{where}/></rdf:RDF></x:xmpmeta>')


class Session:
    def __init__(self, arguments, stderr_path):
        self._stderr = open(stderr_path, "w", encoding="utf-8", errors="replace")
        self.process = subprocess.Popen(arguments, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                        stderr=self._stderr)
        self._lines = queue.Queue()
        self.stray = []
        self._next_id = 1
        threading.Thread(target=self._read, daemon=True).start()

    def _read(self):
        for raw in self.process.stdout:
            self._lines.put(raw.decode("utf-8", errors="replace").rstrip("\r\n"))
        self._lines.put(None)

    def send(self, message):
        self.process.stdin.write((json.dumps(message) + "\n").encode("utf-8"))
        self.process.stdin.flush()

    def request(self, method, params=None, modern=True, timeout=120):
        params = dict(params or {})
        if modern:
            meta = dict(params.get("_meta", {}))
            meta["io.modelcontextprotocol/protocolVersion"] = MODERN
            meta["io.modelcontextprotocol/clientCapabilities"] = {}
            params["_meta"] = meta
        request_id = self._next_id
        self._next_id += 1
        self.send({"jsonrpc": "2.0", "id": request_id, "method": method, "params": params})
        deadline = time.monotonic() + timeout

        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise AssertionError(f"{method}: no answer in {timeout} s")
            line = self._lines.get(timeout=remaining)
            if line is None:
                raise AssertionError(f"{method}: the session ended without answering")
            try:
                message = json.loads(line)
            except json.JSONDecodeError:
                # Nothing but the protocol may reach stdout.
                self.stray.append(line)
                continue
            if message.get("id") == request_id:
                return message

    def call(self, name, arguments=None, timeout=120):
        answer = self.request("tools/call", {"name": name, "arguments": arguments or {}}, timeout=timeout)
        if "error" in answer:
            raise AssertionError(f"{name}: {answer['error']}")
        return answer["result"]

    def close(self, timeout=60):
        self.process.stdin.close()
        try:
            return self.process.wait(timeout=timeout)
        finally:
            self._stderr.close()


def text_of(result):
    return "\n".join(c.get("text", "") for c in result.get("content", []) if c.get("type") == "text")


def catalog_text(exe, language, english):
    """What the catalog beside the program says for an English string, where it says anything."""
    path = os.path.join(os.path.dirname(os.path.abspath(exe)), "languages", f"{language}.po")
    if not os.path.isfile(path):
        return None
    with open(path, encoding="utf-8") as f:
        lines = f.read().splitlines()
    for line, following in zip(lines, lines[1:]):
        if line == f'msgid "{english}"' and following.startswith('msgstr "') and following != 'msgstr ""':
            return following[len('msgstr "'):-1]
    return None


def language_session(exe, root, check, failures):
    """A session that has not made its window names what import_files makes in the user's language, as the window
    and a -tool: call do."""
    july = catalog_text(exe, "fr", "July")
    if not july:
        print("  SKIP  language: there is no French catalog beside the program")
        return None

    profile = os.path.join(root, "french-profile")
    os.makedirs(profile)
    # A profile's settings file as the program writes it - UTF-16 with its mark on Windows, UTF-8 elsewhere; the
    # language is in the unnamed section.
    encoding = "utf-16" if sys.platform == "win32" else "utf-8"
    with open(os.path.join(profile, "diffractor.ini"), "w", encoding=encoding) as f:
        f.write("[]\nlang=fr\n")
    card = os.path.join(root, "french-card")
    os.makedirs(card)
    write_png(os.path.join(card, "IMG_1.png"), xmp=taken("2019-07-03T10:00:00"))
    stderr_path = os.path.join(root, "french-stderr.txt")
    session = Session([exe, "-mcp", f"-profile:{profile}", "-mcp-allow:write"], stderr_path)

    try:
        imported = session.call("import_files", {"source": card, "destination": os.path.join(root, "french-photos"),
                                                 "structure": "{month.text}"}).get("structuredContent", {})
        folders = [os.path.basename(f.get("path", "")) for f in imported.get("folders", [])]
        made = session.call("status").get("structuredContent", {}).get("window", {}).get("made")
        check(folders == [july] and made is False,
              f"a session without its window names the folders it imports into in the user's language ({folders})")
    except (AssertionError, queue.Empty) as e:
        failures.append(str(e) or type(e).__name__)
        print(f"  FAIL  {e}")
    finally:
        try:
            code = session.close()
            check(code == 0, f"the end of input ends the French session ({code})")
        except subprocess.TimeoutExpired:
            session.process.kill()
            check(False, "the end of input ends the French session")

    return stderr_path


def face_samples():
    """libfacedetection's sample photographs, from the archive a build fetched: this repository keeps none of people.
    dd.ps1 builds under build, tools/dd.py under tmp."""
    repo = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    assets = os.path.join("_deps", "facedetection-src", "mobile", "Android", "FaceDetection", "app", "src", "main",
                          "assets")
    for tree in ("build", "tmp"):
        for found in sorted(glob.glob(os.path.join(repo, tree, "*", assets))):
            portrait, crowd = os.path.join(found, "test.jpg"), os.path.join(found, "test2.jpg")
            if os.path.isfile(portrait) and os.path.isfile(crowd):
                return portrait, crowd
    return None


def faces_session(exe, root, check, failures):
    """Name individual faces, review suggestions, hide/unhide, and transfer the book to a fresh profile."""
    samples = face_samples()
    if not samples:
        print("  SKIP  faces: libfacedetection's sample photographs are in no build tree under build or tmp")
        return []

    collection = os.path.join(root, "faces")
    os.makedirs(collection)
    # Distinct renderings of the public portrait: lookalikes, not five copies of one exact signature.
    with open(samples[0], "rb") as f:
        portrait = f.read()
    table = portrait.index(b"\xff\xdb") + 4
    assert portrait[table] == 0  # First 8-bit luminance quantization table.
    for i in range(5):
        variant = bytearray(portrait)
        for k in range(table + 1, table + 65):
            variant[k] = min(255, max(1, round(portrait[k] * (1 + i / 8))))
        with open(os.path.join(collection, f"ann{i + 1}.jpg"), "wb") as f:
            f.write(variant)
    shutil.copy(samples[1], os.path.join(collection, "crowd.jpg"))
    exported = os.path.join(root, "faces.csv")
    stderr_paths = []

    def state(session, wait_s=30):
        return session.call("faces_state", {"wait_s": wait_s}, timeout=wait_s + 30).get("structuredContent", {})

    def rows(st, title):
        return [g for g in st.get("people", []) if g.get("title") == title]

    def turn_on(session):
        session.call("navigate", {"to": collection})
        session.call("wait_until_idle", {"timeout_s": 120}, timeout=150)
        session.call("command_run", {"command": "faces"})
        session.call("ui_act", {"id": "panel/check/Scan for faces in photos", "action": "press"})
        session.call("dialog_respond", {"button": "Scan for faces"})
        state(session, 180)
        # docs/faces.md#31-turning-it-on-and-off: videos are turned on apart, asking again, and what the photos gave is
        # loaded again with them rather than read again.
        session.call("ui_act", {"id": "panel/check/Scan for faces in videos", "action": "press"})
        session.call("dialog_respond", {"button": "Scan for faces"})
        return state(session, 180)

    def select(session, page, cells=None):
        args = {"people": [page]}
        if cells is not None:
            args["cells"] = cells
        return session.call("faces_select", args).get("structuredContent", {})

    def find_listed(items, matches, what):
        found = next((item for item in items if matches(item)), None)
        if found is None:
            raise AssertionError(f"{what} is not among the {len(items)} listed")
        return found

    def named_file(items, file):
        return find_listed(items, lambda i: os.path.basename(i["file"]) == file, f"a face in {file}")

    def assign(session, name):
        # docs/faces.md#95-naming-a-face: the popup's search box is called by its title, as Copy to folder's is.
        session.call("command_run", {"command": "face_name"})
        session.call("dialog_respond", {"fields": {"Name faces": name}, "button": "Name faces"})
        return state(session)

    for profile in ("faces-profile", "faces-profile2"):
        if profile == "faces-profile2":
            original = collection
            collection = os.path.join(root, "different-library")
            os.makedirs(collection)
            for old, new in (("ann1.jpg", "renamed.jpg"), ("ann2.jpg", "another.jpg"),
                             ("ann1.jpg", "copy.jpg"), ("ann3.jpg", "unrelated-name.jpg"),
                             ("crowd.jpg", "party.jpg")):
                shutil.copy(os.path.join(original, old), os.path.join(collection, new))
        stderr_paths.append(os.path.join(root, f"{profile}-stderr.txt"))
        session = Session([exe, "-mcp", f"-profile:{os.path.join(root, profile)}", f"-collection:{collection}",
                           "-mcp-allow:write"], stderr_paths[-1])
        try:
            st = turn_on(session)
            search = st.get("face_search", {})
            check(search.get("enabled") is True and search.get("settled") is True and search.get("faces", 0) >= 4 and
                  search.get("photos") is True and search.get("videos") is True,
                  f"face search, turned on for photos then videos from the Faces view's checks, reads every picture ({search})")

            if profile == "faces-profile2":
                session.call("faces_data", {"import": exported})
                st = state(session)
                check(bool(rows(st, "Ann")) and bool(rows(st, "Alex")), "a fresh profile imports both people")
                ann = select(session, "Ann")["faces"]["items"]
                check({os.path.basename(i["file"]) for i in ann if i["member"] == "confirmed"} ==
                      {"renamed.jpg", "another.jpg", "copy.jpg"}, "exact faces under new paths, including copies, stay confirmed")
                check(all(os.path.basename(i["file"]) != "unrelated-name.jpg" for i in ann),
                      "the rejected face is not offered again after export/import")
                continue

            check(bool(rows(st, "Unknown")) and bool(rows(st, "Hidden")) and not rows(st, "Unnamed"),
                  "an unlabelled collection starts with Unknown and Hidden, not inferred people")
            unknown = select(session, "Unknown")["faces"]["items"]
            first = named_file(unknown, "ann1.jpg")
            select(session, "Unknown", [first["cell"]])
            assign(session, "Ann")
            person = select(session, "Ann")["faces"]
            check(person["members"].get("confirmed") == 1 and person["members"].get("suggested", 0) >= 4,
                  "naming a face confirms only that face; similar photos are suggestions")
            # docs/faces.md#92-faces: a suggestion's third shortcut asks for the name of that face alone, offering at a
            # press nobody it is already shown as.
            suggestion = find_listed(person["items"], lambda i: i["member"] == "suggested", "a suggested face")
            shortcuts = suggestion.get("shortcuts", [])
            labels = [s.get("label") for s in shortcuts]
            check(labels == ["Confirm Ann", "Not Ann", "Name as someone else"],
                  f"a suggestion has three shortcuts, each with where it is ({labels})")
            someone_else = next((s for s in shortcuts if s.get("label") == "Name as someone else" and s.get("at")), None)
            check(someone_else is not None, "and the third is on screen to press")
            if someone_else:
                x, y = someone_else["at"]
                pressed = session.call("ui_input", {"steps": f"point at {x} {y}\nclick"}).get("structuredContent", {})
                asked = (session.call("ui_state").get("structuredContent", {}).get("dialogs") or [{}])[-1]
                offered = [r.get("text") for r in asked.get("rows", [])]
                check(asked.get("title") == "Name face" and "Ann" not in offered,
                      f"Name as someone else asks for one face's name, not offering Ann ({asked.get('title')}, {offered})")
                if asked.get("title"):
                    session.call("dialog_respond", {"cancel": True})
                # The click's steps finish once the dialog they opened is answered.
                if pressed.get("job"):
                    session.call("job_wait", {"job": pressed["job"], "wait_s": 30}, timeout=60)
            second = named_file(person["items"], "ann2.jpg")
            pending = select(session, "Unknown")["faces"]["items"]
            check(not any(os.path.basename(i["file"]) == "ann2.jpg" for i in pending),
                  "naming one face clears its suggested matches from Unknown without confirming them")
            select(session, "Ann", [second["cell"]])
            session.call("ui_act", {"id": "status/button/Confirm Ann", "action": "press"})
            state(session)
            person = select(session, "Ann")["faces"]
            check(person["members"].get("confirmed") == 2, "Confirm changes only the selected suggestion")
            third = named_file(person["items"], "ann3.jpg")
            select(session, "Ann", [third["cell"]])
            session.call("ui_act", {"id": "status/button/Not Ann", "action": "press"})
            state(session)
            unknown = select(session, "Unknown")["faces"]["items"]
            select(session, "Unknown", [named_file(unknown, "ann3.jpg")["cell"]])
            session.call("command_run", {"command": "face_hide"})
            state(session)
            hidden = select(session, "Hidden")["faces"]["items"]
            check(len(hidden) == 1 and os.path.basename(hidden[0]["file"]) == "ann3.jpg",
                  "hiding a rejected face hides only it")
            # A key given to the view takes the keyboard there first, away from the bar button pressed last.
            select(session, "Hidden", [hidden[0]["cell"]])
            session.call("ui_act", {"id": "view/content/faces", "action": "key", "key": "h"})
            state(session)
            unknown = select(session, "Unknown")["faces"]["items"]
            check(not select(session, "Hidden")["faces"]["items"] and
                  any(os.path.basename(i["file"]) == "ann3.jpg" for i in unknown),
                  "H, given to the Faces view, shows the hidden face again")
            select(session, "Unknown", [named_file(unknown, "ann3.jpg")["cell"]])
            session.call("ui_act", {"id": "view/content/faces", "action": "key", "key": "h"})
            state(session)
            hidden = select(session, "Hidden")["faces"]["items"]
            check(len(hidden) == 1 and os.path.basename(hidden[0]["file"]) == "ann3.jpg", "and H hides it again")
            select(session, "Hidden", [hidden[0]["cell"]])
            assign(session, "Alex")
            check(not select(session, "Hidden")["faces"]["items"], "naming a hidden face reveals it")
            check(select(session, "Alex")["faces"]["members"].get("confirmed") == 1, "Alex has one confirmed face")
            session.call("ui_act", {"id": "status/button/Undo", "action": "press"})
            state(session)
            hidden = select(session, "Hidden")["faces"]["items"]
            check(len(hidden) == 1, "undoing the assignment restores the hidden state")
            select(session, "Hidden", [hidden[0]["cell"]])
            session.call("command_run", {"command": "face_show_again"})
            state(session)
            check(all(os.path.basename(i["file"]) != "ann3.jpg" for i in select(session, "Ann")["faces"]["items"]),
                  "showing a face again does not clear Not Ann")
            # docs/faces.md#62-marks: N marks a face not a face - hidden, listed apart under Hidden and no longer counted
            # among the faces found - and Show again brings it back.
            found = state(session).get("face_search", {}).get("faces", 0)
            unknown = select(session, "Unknown")["faces"]["items"]
            select(session, "Unknown", [named_file(unknown, "ann3.jpg")["cell"]])
            session.call("ui_act", {"id": "view/content/faces", "action": "key", "key": "n"})
            marked = state(session).get("face_search", {})
            hidden = select(session, "Hidden")["faces"]["items"]
            check(len(hidden) == 1 and hidden[0].get("not_a_face") is True and marked.get("not_faces") == 1 and
                  marked.get("faces") == found - 1,
                  f"N marks a face not a face, listed under Hidden and counted as no face ({found}, {marked})")
            select(session, "Hidden", [hidden[0]["cell"]])
            session.call("command_run", {"command": "face_show_again"})
            shown_again = state(session).get("face_search", {})
            check(not select(session, "Hidden")["faces"]["items"] and shown_again.get("not_faces") == 0 and
                  shown_again.get("faces") == found, f"and Show again brings it back ({shown_again})")
            unknown = select(session, "Unknown")["faces"]["items"]
            select(session, "Unknown", [named_file(unknown, "ann3.jpg")["cell"]])
            assign(session, "Alex")
            session.call("ui_act", {"id": "status/button/Alex", "action": "press"})
            check(state(session)["faces"]["members"].get("confirmed") == 1, "the receipt opens Alex")
            # docs/faces.md#95-naming-a-face: a face as like Alex as Ann stays in Unknown, and naming it lists the person it
            # is most like, chosen; choosing a row names it and closes the popup at once.
            unknown = select(session, "Unknown")["faces"]["items"]
            alike = next((i for i in unknown if os.path.basename(i["file"]) in ("ann4.jpg", "ann5.jpg")), None)
            check(alike is not None, "a face as like Alex as Ann stays in Unknown")
            if alike:
                select(session, "Unknown", [alike["cell"]])
                session.call("command_run", {"command": "face_name"})
                asked = (session.call("ui_state").get("structuredContent", {}).get("dialogs") or [{}])[-1]
                listed = asked.get("rows", [])
                offered = [r.get("text") for r in listed]
                check("Alex" in offered and bool(listed) and listed[0].get("selected") is True,
                      f"naming it lists Alex, the most likely first and chosen ({listed})")
                if "Alex" in offered:
                    session.call("dialog_respond", {"choose": "Alex"})
                    state(session)
                    named = select(session, "Alex")["faces"]["members"].get("confirmed")
                    left = session.call("ui_state").get("structuredContent", {}).get("dialogs")
                    check(named == 2 and not left, f"choosing Alex names it and closes the popup ({named}, {left})")
                    session.call("ui_act", {"id": "status/button/Undo", "action": "press"})
                    state(session)
                else:
                    session.call("dialog_respond", {"cancel": True})
            for button in ("Cancel", "OK"):
                select(session, "Alex")
                session.call("command_run", {"command": "face_rename_person"})
                prompt = session.call("dialog_respond", {"fields": {"Name": " ann "}, "button": "OK"})
                check("Combine Alex with Ann?" in text_of(prompt), "Rename asks before merging into the existing spelling")
                session.call("dialog_respond", {"button": button})
                current = state(session)
                if button == "Cancel":
                    check(bool(rows(current, "Alex")) and select(session, "Ann")["faces"]["members"].get("confirmed") == 2,
                          "Cancel keeps both people and their confirmations")
                else:
                    check(not rows(current, "Alex") and select(session, "Ann")["faces"]["members"].get("confirmed") == 3,
                          "OK combines into Ann; Alex's confirmed face overrides its earlier Not Ann")
            session.call("ui_act", {"id": "status/button/Undo", "action": "press"})
            check(bool(rows(state(session), "Alex")), "Undo restores the separate identities before export")
            # A panel button scrolled out of sight is scrolled to and pressed in one call, as a user scrolls to it.
            session.call("window", {"width": 1100, "height": 640})
            panel = session.call("ui_controls", {"scope": "panel"}).get("structuredContent", {}).get("controls", [])
            delete = find_listed(panel, lambda c: c["id"] == "panel/button/Delete face data",
                                 "the Delete face data button")
            pressed = session.call("ui_act", {"id": delete["id"], "action": "press"})
            asked = session.call("ui_state").get("structuredContent", {}).get("dialogs") or []
            check(delete.get("scrolled_away") is True and any(d.get("title") == "Delete face data" for d in asked),
                  f"a panel button scrolled away is pressed once scrolled into view ({text_of(pressed)[:80]})")
            if asked:
                session.call("dialog_respond", {"cancel": True})
            session.call("faces_data", {"export": exported})
            with open(exported, encoding="utf-8-sig") as f:
                data = f.read()
            check(data.startswith("Diffractor faces,5") and ".jpg" not in data and collection not in data,
                  "the exported face signatures include no photo filenames or paths")
            session.call("command_run", {"command": "view_items"})
            session.call("select", {"names": ["ann1.jpg"]})
            session.call("wait_until_idle", {"timeout_s": 60}, timeout=90)
            shown = state(session).get("picture", {}).get("faces", [])
            check(len(shown) == 1 and shown[0].get("name") == "Ann" and not shown[0].get("offered"),
                  "the picture overlay uses the confirmed name")

            session.call("resize_window", {"width": 1600, "height": 1000})
            window = session.call("list_windows")["structuredContent"]["windows"][0]
            sidebar = session.call("ui_controls", {"scope": "sidebar"})["structuredContent"]["controls"]
            face_strip = find_listed(sidebar, lambda c: c["id"] == "sidebar/canvas/faces", "the sidebar face strip")
            check(face_strip.get("bounds") and not face_strip.get("scrolled_away"), "the face strip is visible")
            if face_strip.get("bounds") and not face_strip.get("scrolled_away"):
                x, y, width, height = face_strip["bounds"]
                center_y = (y + height / 2) / window["height"]
                first = (x + height / 2) / window["width"]
                session.call("ui_input", {"steps": f"point at {first} {center_y}\nclick"})
                session.call("wait_until_idle", {"timeout_s": 60}, timeout=90)
                search = session.call("ui_state").get("structuredContent", {}).get("search", "")
                scope, _, name = search.partition(":")
                check(scope == "person" and name.strip().strip('"') == "Ann",
                      f"clicking a sidebar face searches for that person ({search})")
                end = (x + width - height / 2) / window["width"]
                session.call("ui_input", {"steps": f"point at {end} {center_y}\nclick"})
                view = session.call("ui_state").get("structuredContent", {}).get("view")
                check(view == "faces", f"the face strip's corner button opens Faces ({view})")

            check(not session.stray, f"nothing but the protocol on stdout ({session.stray[:3]})")
        except (AssertionError, queue.Empty, KeyError, IndexError, TypeError) as e:
            failures.append(str(e) or type(e).__name__)
            print(f"  FAIL  faces: {e!r}")
        finally:
            try:
                code = session.close()
                check(code == 0, f"the end of input ends the faces session ({code})")
            except subprocess.TimeoutExpired:
                session.process.kill()
                check(False, "the end of input ends the faces session")

    return stderr_paths


def windows_prompt(session, collection, check):
    """A file another process holds open stops Delete at Windows' own File In Use prompt. The session lists it with
    Diffractor's dialogs, marked system, with its buttons; wait_until_idle answers with it at once rather than waiting
    out its time; and dialog_respond cancels it, keeping the file."""
    import ctypes
    import ctypes.wintypes as wintypes

    held = os.path.join(collection, "held.png")
    write_png(held)
    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.CreateFileW.restype = wintypes.HANDLE
    invalid = wintypes.HANDLE(-1).value
    # Held open, shared with nobody - once the session has let go of it, as it reads what arrives in its collection.
    handle = invalid
    for _ in range(100):
        handle = kernel32.CreateFileW(held, 0x80000000, 0, None, 3, 0, None)  # GENERIC_READ, OPEN_EXISTING
        if handle not in (None, invalid):
            break
        time.sleep(0.1)
    check(handle not in (None, invalid), "a file is held open by another program")
    try:
        session.call("command_run", {"command": "view_close"})
        session.call("navigate", {"to": collection})
        session.call("wait_until_idle", {"timeout_s": 60}, timeout=90)
        chosen = session.call("select", {"names": ["held.png"]}).get("structuredContent", {})
        asked = session.call("command_run", {"command": "tool_delete"})
        check(chosen.get("selected") == 1 and "Delete" in text_of(asked),
              f"Delete asks before it deletes the held file ({text_of(asked)[:120]!r})")
        answered = session.call("dialog_respond", {"button": "Delete"}).get("structuredContent", {})
        prompts = [d for d in answered.get("dialogs", []) if d.get("system")]
        check(prompts and prompts[-1].get("buttons"),
              f"a prompt Windows shows during Delete is listed with the dialogs, with its buttons ({prompts})")
        waited = session.call("wait_until_idle", {"timeout_s": 30}, timeout=60)
        content = waited.get("structuredContent", {})
        check(content.get("idle") is False and content.get("waited_s", 30) < 10 and content.get("dialogs"),
              f"wait_until_idle answers with it at once ({text_of(waited)[:120]!r})")
        session.call("dialog_respond", {"cancel": True})
        left = [d for d in session.call("ui_state").get("structuredContent", {}).get("dialogs", []) if d.get("system")]
        check(not left and os.path.isfile(held), f"and dialog_respond cancels it, keeping the file ({left})")
    finally:
        if handle not in (None, invalid):
            kernel32.CloseHandle(handle)


def write_alternate_video_fixture(path, first_colour, second_colour):
    def chunk(kind, data):
        return kind + struct.pack("<I", len(data)) + data + b"\0" * (len(data) % 2)

    width, height, fps, count = 128, 96, 8, 32
    frame_bytes = width * height * 3
    avih = struct.pack("<14I", 1000000 // fps, 2 * frame_bytes * fps, 0, 0x10, count, 0, 2,
                       frame_bytes, width, height, 0, 0, 0, 0)
    strh = struct.pack("<4s4sIHH8I4h", b"vids", b"DIB ", 0, 0, 0, 0, 1, fps, 0, count,
                       frame_bytes, 0xFFFFFFFF, 0, 0, 0, width, height)
    strf = struct.pack("<IiiHHIIiiII", 40, width, height, 1, 24, 0, frame_bytes, 0, 0, 0, 0)

    def stream(title):
        return chunk(b"LIST", b"strl" + chunk(b"strh", strh) + chunk(b"strf", strf) + chunk(b"strn", title + b"\0"))

    header = chunk(b"LIST", b"hdrl" + chunk(b"avih", avih) + stream(b"Primary angle") + stream(b"Alternate angle"))
    keys = [b"00db", b"01db"]
    frames = [chunk(key, bytes(reversed(colour)) * (width * height))
              for key, colour in zip(keys, (first_colour, second_colour))]
    index = b"".join(struct.pack("<4sIII", key, 0x10, 4 + i * len(frames[0]), frame_bytes)
                     for i, key in enumerate(keys * count))
    with open(path, "wb") as f:
        f.write(chunk(b"RIFF", b"AVI " + header + chunk(b"LIST", b"movi" + b"".join(frames) * count) +
                      chunk(b"idx1", index)))


def window_lifetimes_session(exe, root, check):
    collection = os.path.join(root, "window-lifetimes")
    second_library = os.path.join(root, "second-library")
    remote = os.path.join(root, "sync-target")
    os.makedirs(collection)
    os.makedirs(second_library)
    os.makedirs(remote)
    for name in ("library-a", "library-b"):
        os.makedirs(os.path.join(collection, name))
    collage_colours = {"red.png": (218, 31, 57), "green.png": (36, 181, 74), "blue.png": (26, 96, 219)}
    for name, colour in collage_colours.items():
        write_png(os.path.join(second_library, name), width=480, height=360, colour=colour)
    first_angle, second_angle = bytes((210, 40, 40)), bytes((40, 190, 40))
    write_alternate_video_fixture(os.path.join(second_library, "angles.avi"), first_angle, second_angle)
    with open(os.path.join(second_library, "angles.en.srt"), "wb") as captions:
        captions.write(b"1\r\n00:00:01,000 --> 00:00:03,000\r\nPlain captions\r\n\r\n"
                       b"2\r\n00:00:03,100 --> 00:00:03,900\r\nNext caption\r\n\r\n")
    path = os.path.join(collection, "photo.png")
    notes_url = "https://example.invalid/notes?id=1&show=2"
    credits_url = "mailto:editor@example.invalid"
    caption = f"Field notes {notes_url}"
    synopsis = f"Photo credits {credits_url}"
    photo_xmp = taken("2019-07-03T10:00:00").replace(
        '/></rdf:RDF>',
        ' xmlns:dc="http://purl.org/dc/elements/1.1/"'
        ' xmlns:xmpDM="http://ns.adobe.com/xmp/1.0/DynamicMedia/"'
        f' xmpDM:synopsis="{escape(synopsis)}" xmpDM:logComment="{escape(caption)}">'
        f'<dc:description><rdf:Alt><rdf:li xml:lang="x-default">{escape(caption)}</rdf:li></rdf:Alt></dc:description>'
        '</rdf:Description></rdf:RDF>')
    write_png(path, xmp=photo_xmp, exif_xmp=taken("2012-01-02T03:04:05"))
    write_png(os.path.join(collection, "library-a", "nested.png"))
    with wave.open(os.path.join(collection, "sound.wav"), "wb") as audio:
        audio.setparams((2, 2, 22050, 0, "NONE", "not compressed"))
        pulse = [20000] * 25 + [-20000] * 25
        audio.writeframes(b"".join(struct.pack("<hh", pulse[i], pulse[(2 * i) % len(pulse)])
                                   for i in range(len(pulse))) * 4410)
    stderr_path = os.path.join(root, "stderr-lifetimes.txt")
    session = Session([exe, "-mcp", "-mcp-ui:offscreen", "-mcp-allow:write,capture",
                       f"-profile:{os.path.join(root, 'lifetime-profile')}",
                       f"-collection:{collection}\n{second_library}", collection], stderr_path)

    def call(tool, **arguments):
        result = session.call(tool, arguments)
        assert not result.get("isError"), f"{tool} {arguments}: {text_of(result)}"
        return result.get("structuredContent", {})

    def settle():
        idle = call("wait_until_idle", timeout_s=15)
        assert idle.get("idle"), f"window did not settle: {idle}"

    def playback_state(playing):
        deadline = time.monotonic() + 3
        while True:
            media = call("ui_state").get("media", {})
            if media.get("playing") is playing or time.monotonic() >= deadline:
                return media
            time.sleep(0.05)

    def library_types():
        return [c for c in call("ui_controls", scope="panel")["controls"] if c["kind"] == "combo"]

    def library_type(row):
        control = library_types()[row]
        if control.get("scrolled_away"):
            call("ui_act", id=control["id"], action="focus")
            settle()
            control = next(c for c in library_types() if c["id"] == control["id"])
        assert not control.get("scrolled_away") and control["bounds"][2] > 0, control
        return control

    def gallery_control(label, kind):
        controls = call("ui_controls", scope="view", contains=label)["controls"]
        match = next((c for c in controls if c["kind"] == kind and c["label"].lower() == label.lower()), None)
        assert match is not None, (label, kind, controls)
        return match

    def status_controls():
        return call("ui_controls", scope="status")["controls"]

    def status_names():
        return [node["name"] for node in call("snapshot", view="status")["nodes"]]

    def status_command(command):
        return next(c for c in status_controls() if c.get("command") == command)

    def click_control(control):
        window = call("list_windows")["windows"][0]
        x, y, width, height = control["bounds"]
        result = call("ui_input", steps=f"point at {(x + width / 2) / window['width']} "
                                       f"{(y + height / 2) / window['height']}\nclick")
        return result.get("job")

    def wait_click(job):
        if job:
            call("job_wait", job=job, wait_s=10)

    try:
        session.request("initialize", {"protocolVersion": LEGACY, "capabilities": {},
                                       "clientInfo": {"name": "lifetime", "version": "1"}}, modern=False)
        call("window", width=1280, height=800)
        call("navigate", to=collection)
        settle()
        check(call("ui_state").get("found") == 4, "the first listing keeps both subfolders while indexing runs")
        call("command_run", command="playback_auto_play")

        status = status_controls()
        by_command = {c.get("command"): c for c in status}
        photos = by_command["filter_photos"]
        group = by_command["menu_group_toolbar"]
        names = status_names()
        total_index = next(i for i, name in enumerate(names) if name.startswith("2|"))
        check(all(name in by_command for name in ("options", "menu_tools", "playback_menu")) and
              photos["bounds"][0] < by_command["browse_recursive"]["bounds"][0] < group["bounds"][0] and
              total_index < names.index(group["label"]) and group["label"].startswith("Grouped by"),
              "Items shows the leading menus, then filter controls, followed by totals and grouping")
        job = click_control(group)
        check(any(c.get("command") == "group_extension" for c in call("ui_controls", scope="menu")["controls"]),
              "the Items grouping button opens the grouping menu")
        call("menu_respond", command="group_extension")
        wait_click(job)
        settle()
        check("Extension" in status_command("menu_group_toolbar")["label"],
              "choosing a grouping from the Items toolbar changes the listing")
        wait_click(click_control(status_command("filter_photos")))
        settle()
        photos = status_command("filter_photos")
        filtered_names = status_names()
        check(photos.get("checked") and any(name.startswith("1|") for name in filtered_names),
              f"the photo filter stays pressed and totals count only displayed photos "
              f"({photos.get('checked')}, {filtered_names})")
        wait_click(click_control(photos))
        settle()
        check(any(name.startswith("2|") for name in status_names()),
              "turning the filter off restores the unfiltered totals")

        # The same recovery belongs above partial results and at the centre of an empty pane.
        wait_click(click_control(status_command("filter_photos")))
        settle()
        partial = gallery_control("Clear filters", "link")
        wait_click(click_control(partial))
        settle()
        check(not status_command("filter_photos").get("checked") and any(name.startswith("2|") for name in status_names()),
              "the notice above partial results clears the media filter")
        wait_click(click_control(status_command("filter_photos")))
        settle()
        call("ui_act", id="status/edit/filter", action="type", text="no-matching-name")
        settle()
        reveal = gallery_control("Clear filters", "link")
        nodes = call("snapshot", view="items")["nodes"]
        check(any(n.get("name") == "No visible items" for n in nodes)
              and not any(n.get("name") == "Nothing found." for n in nodes)
              and partial["bounds"][1] < reveal["bounds"][1] < 600,
              "the empty pane explains the filters and moves recovery below the heading")
        wait_click(click_control(reveal))
        settle()
        box = next(c for c in status_controls() if c["id"] == "status/edit/filter")
        check(not box.get("text") and not status_command("filter_photos").get("checked")
              and any(name.startswith("2|") for name in status_names()),
              "showing filtered items clears both filters and restores the listing")

        call("select", names=["photo.png"])
        call("window", width=1000, height=700)
        settle()
        sized = call("list_windows")["windows"][0]
        opening = status_command("menu_open_status")
        grouping = status_command("menu_group_toolbar")
        x, _, width, _ = grouping["bounds"]
        check(width > grouping["bounds"][3] + 2 and x + width < sized["width"] and
              opening["bounds"][2] <= opening["bounds"][3] + 2,
              f"a narrow Items bar compacts Open to an icon and keeps Group/Sort inside the window "
              f"({opening['bounds']}, {grouping['bounds']}, window {sized['width']})")
        for command, entry in (("menu_tools", "tool_edit"), ("playback_menu", "playback_volume50")):
            job = click_control(status_command(command))
            check(any(c.get("command") == entry for c in call("ui_controls", scope="menu")["controls"]),
                  f"the compact {command} button opens its menu")
            call("menu_respond", cancel=True)
            wait_click(job)
        call("window", width=850, height=700)
        settle()
        sized = call("list_windows")["windows"][0]
        grouping = status_command("menu_group_toolbar")
        x, _, width, _ = grouping["bounds"]
        check(width > 0 and width <= grouping["bounds"][3] + 2 and x + width < sized["width"],
              f"the compact grouping button fits as an icon at {sized['width']} px "
              f"({grouping['label']}, {grouping['bounds']})")
        call("window", width=1600, height=1000)
        settle()
        fullscreen = gallery_control("Fullscreen", "button")
        star = gallery_control("Rate as 3 stars", "button")
        open_button = gallery_control("Open", "button")
        tools_button = gallery_control("Tools", "button")
        panel_right = max(c["bounds"][0] + c["bounds"][2] for c in (star, tools_button))
        # A hosted desktop can cap the requested width, wrapping the file actions as a group.
        wrapped = call("window")["width"] < 1600 and open_button["bounds"][1] >= star["bounds"][1] + star["bounds"][3]
        check(fullscreen["bounds"][1] == star["bounds"][1]
              and fullscreen["bounds"][0] + fullscreen["bounds"][2] <= star["bounds"][0]
              and (wrapped or (star["bounds"][1] == open_button["bounds"][1]
                               and star["bounds"][0] + star["bounds"][2] <= open_button["bounds"][0]))
              and open_button["bounds"][1] == tools_button["bounds"][1]
              and open_button["bounds"][0] + open_button["bounds"][2] <= tools_button["bounds"][0],
              f"viewing, grading and file actions share the title row when they fit "
              f"(fullscreen={fullscreen['bounds']}, star={star['bounds']}, open={open_button['bounds']})")
        detail_controls = call("ui_controls", scope="view", contains="Hide verbose metadata")["controls"]
        if any(c["kind"] == "link" and c["label"] == "Hide verbose metadata" for c in detail_controls):
            call("command_run", command="verbose_metadata")
            settle()
        verbose = gallery_control("Show verbose metadata", "link")
        verbose_center = verbose["bounds"][0] + verbose["bounds"][2] / 2
        panel_left = min(c["bounds"][0] for c in (fullscreen, open_button))
        check(panel_left <= verbose_center <= panel_right,
              f"the metadata link stays with the preview ({verbose['bounds']}, right={panel_right})")
        rate_label = gallery_control("Rate or Label", "button")
        job = click_control(rate_label)
        check(any(c.get("command") == "rate_none" for c in call("ui_controls", scope="menu")["controls"]),
              "the preview label button opens the rating and label menu")
        call("menu_respond", cancel=True)
        wait_click(job)
        wait_click(click_control(gallery_control("Rate as 3 stars", "button")))
        settle()
        item = call("item_info", path=os.path.join(collection, "photo.png"))
        check(item.get("metadata", {}).get("rating") == 3,
              "clicking the third star writes the rating on the selected photo")
        call("command_run", command="verbose_metadata")
        settle()
        verbose_nodes = call("snapshot", view="items")["nodes"]
        names = [n["name"] for n in verbose_nodes]
        prop = next((n for n in verbose_nodes if n["role"] == "tree_item" and
                     n["name"] == "exif:DateTimeOriginal" and n.get("text", "").startswith("2019-07-03")), None)
        check(prop is not None and "Raw data" not in names,
              "the XMP block opens to its parsed properties instead of a duplicate raw packet")
        panel_names = names[names.index("Metadata"):] if "Metadata" in names else []
        check(prop is not None and all(name in panel_names for name in ("Copy to clipboard", "Hide verbose metadata"))
              and panel_names.index("Copy to clipboard") < panel_names.index(prop["name"])
              < panel_names.index("Hide verbose metadata"),
              f"the metadata title and Copy precede the properties, and the Hide link follows them ({panel_names})")
        ifd = next((n for n in verbose_nodes if n["role"] == "tree_item" and "(IFD0)" in n["name"]), None)
        check(ifd is not None, "the photo exposes its EXIF directory")
        if ifd:
            call("act", view="items", id=ifd["id"], key=ifd["key"], action="expand")
            exif_nodes = call("snapshot", view="items")["nodes"]
            check(any(n["role"] == "tree_item" and n["name"] == "XMLPacket" for n in exif_nodes) and
                  any(n["role"] == "tree_item" and n["name"] == "exif:DateTimeOriginal" and
                      n.get("text", "").startswith("2012-01-02")
                      for n in exif_nodes), "the EXIF XMLPacket expands into its own properties")
        call("select", names=["sound.wav"])
        settle()
        # The audio monitor can push the tree below the pane's snapshot viewport.
        if gallery_control("Hide verbose metadata", "link").get("scrolled_away"):
            window = call("list_windows")["windows"][0]
            call("ui_input", steps=f"point at {verbose_center / window['width']} 0.69\nwheel down 12")
            settle()
        window = call("list_windows")["windows"][0]
        deadline = time.monotonic() + 60
        while True:
            streams = call("snapshot", view="items")["nodes"]
            audio = next((n for n in streams if n["role"] == "tree_item" and
                          n["name"].casefold().startswith("#0 audio")), None)
            stale = any(n["role"] == "tree_item" and n["name"].startswith("XMP") for n in streams) or any(
                n["role"] == "tree_item" and n["name"] == "XMLPacket" for n in streams)
            if (audio is not None and not stale) or time.monotonic() >= deadline:
                break
            hide = gallery_control("Hide verbose metadata", "link")
            if audio is None or hide.get("scrolled_away"):
                call("ui_input", steps=f"point at {verbose_center / window['width']} 0.69\nwheel down 2")
                settle()
            else:
                time.sleep(0.1)
        visible_rows = [(n["role"], n["name"], n.get("text", "")) for n in streams]
        check(audio is not None and
              not any(n["role"] == "tree_item" and n["name"].startswith("XMP") for n in streams) and
              not any(n["role"] == "tree_item" and n["name"] == "XMLPacket" for n in streams),
              f"selecting a WAV replaces the previous photo's blocks with an audio stream ({visible_rows})")
        if audio:
            call("act", view="items", id=audio["id"], key=audio["key"], action="expand")
            rows = call("snapshot", view="items")["nodes"]
            facts = [(n["name"], n.get("text", "")) for n in rows if n["role"] == "tree_item" and n.get("value") == 2]
            check(any(name.lower() == "codec" and value.lower().startswith("pcm") for name, value in facts),
                  f"expanding the WAV stream shows its actual codec ({facts})")
        call("select", names=["photo.png"])
        settle()
        call("command_run", command="verbose_metadata")
        settle()
        check(not any(n["role"] == "tree_item" and "XMP" in n["name"]
                      for n in call("snapshot", view="items")["nodes"]),
              "closing verbose metadata hides the metadata tree")
        for label, entry in (("Open", "browse_open_containingfolder"), ("Tools", "tool_edit")):
            preview = next(c for c in call("ui_controls", scope="view", contains=label)["controls"]
                           if c["kind"] == "button" and c["label"] == label and c["bounds"][2] > 0)
            job = click_control(preview)
            check(any(c.get("command") == entry for c in call("ui_controls", scope="menu")["controls"]),
                  f"the selection panel's {label} button opens its menu")
            call("menu_respond", cancel=True)
            wait_click(job)
        def visible_prose(text):
            return sum(n.get("text") == text for n in call("snapshot", view="items")["nodes"])

        duplicate = next(c for c in call("ui_controls", scope="view", contains="Comment:")["controls"]
                         if c["kind"] == "button" and c["label"].startswith("Comment:"))
        synopsis_row = gallery_control(f"Synopsis: {synopsis}", "button")
        check(caption not in duplicate["label"] and visible_prose(caption) == 1 and visible_prose(synopsis) == 0,
              "the first description is open and the remaining fields start as one-line summaries")
        link_button = gallery_control("Choose a link to open", "button")
        job = click_control(link_button)
        links = [c["label"] for c in call("ui_controls", scope="menu")["controls"] if c["kind"] == "item"]
        check(links == [notes_url, credits_url],
              f"the description link button opens one menu entry per distinct address ({links})")
        call("menu_respond", cancel=True)
        wait_click(job)
        wait_click(click_control(duplicate))
        wait_click(click_control(synopsis_row))
        check(visible_prose(caption) == 2 and visible_prose(synopsis) == 1,
              "opening a duplicate and a distinct field reveals their full text independently")
        wait_click(click_control(gallery_control(duplicate["label"], "button")))
        check(visible_prose(caption) == 1 and visible_prose(synopsis) == 1,
              "closing the duplicate leaves the distinct field open")
        call("select", names=["sound.wav"])
        settle()
        check(not call("ui_controls", scope="view", contains="Choose a link to open")["controls"],
              "selecting an item without links hides the description link button")
        call("select", none=True)
        settle()
        png = gallery_control("png", "link")
        wav = gallery_control("wav", "link")
        detail_buttons = call("ui_controls", scope="view", contains="Toggle thumbnails or details")["controls"]

        def details_for(title):
            _, top, _, height = title["bounds"]
            centre = top + height / 2
            matches = [c for c in detail_buttons if c["bounds"][1] <= centre < c["bounds"][1] + c["bounds"][3]]
            assert len(matches) == 1, f"expected one Details button alongside {title['label']} ({matches})"
            return matches[0]

        photo_details = details_for(png)
        sound_details = details_for(wav)
        assert photo_details["id"] != sound_details["id"], "gallery buttons must name their own group"
        window = call("list_windows")["windows"][0]
        x, y, width, height = photo_details["bounds"]
        call("ui_input", steps=f"point at {(x + width / 2) / window['width']} "
                               f"{(y + height / 2) / window['height']}\nclick")
        settle()
        details = {c["id"]: c for c in call("ui_controls", scope="view",
                                           contains="Toggle thumbnails or details")["controls"]}
        photo_checked = details[photo_details["id"]]["checked"]
        sound_checked = details[sound_details["id"]]["checked"]
        check(photo_checked != photo_details["checked"] and sound_checked == sound_details["checked"],
              f"clicking Details changes only the PNG group (PNG {photo_details['checked']} -> {photo_checked}, "
              f"WAV {sound_details['checked']} -> {sound_checked})")
        call("ui_act", id=photo_details["id"])
        settle()
        restored = call("ui_controls", scope="view", contains=photo_details["id"])["controls"]
        check(restored and restored[0]["checked"] == photo_details["checked"],
              "the same header button returns its group to the previous presentation")
        call("ui_act", id=png["id"])
        settle()
        refined = call("ui_state")
        check(refined.get("found") == 1 and "png" in refined.get("search", ""),
              "the PNG heading refines the current folder to its PNG file")

        call("navigate", to=collection)
        settle()
        call("ui_act", id=gallery_control("Show items in subfolders", "button")["id"])
        settle()
        recursive = call("ui_state")
        check(any(os.path.basename(item) == "nested.png" for item in recursive.get("items", [])),
              "the Folders header includes items from subfolders")
        call("navigate", to=collection)
        settle()
        call("ui_act", id=gallery_control("New Folder", "button")["id"])
        settle()
        check(os.path.isdir(os.path.join(collection, "New Folder")), "the Folders header creates a folder in scope")

        call("command_run", command="select_nothing")
        call("ui_input", steps="key f11")
        settle()
        temporary = call("ui_state")
        check(temporary.get("full_screen") and temporary.get("selected") == 1,
              "F11 temporarily selects a listed item when nothing was selected")
        call("ui_input", steps="key ctrl+shift+space")
        settle()
        windowed = call("ui_state")
        check(windowed.get("selected") == 0 and not windowed.get("full_screen"),
              "Ctrl+Shift+Space leaves fullscreen and drops the unchanged temporary selection")

        call("select", names=["photo.png", "sound.wav"])
        photo_node = next(node for node in call("snapshot", view="items")["nodes"]
                          if node.get("role") == "list_item" and node.get("name") == "photo.png")
        call("act", view="items", id=photo_node["id"], action="focus")
        call("ui_input", steps="key enter")
        settle()
        media = call("ui_state")
        check(media.get("full_screen") and {os.path.basename(p) for p in media.get("selection", [])} ==
              {"photo.png", "sound.wav"},
              f"Enter keeps the complete media selection in fullscreen ({media.get('selection')})")
        call("ui_input", steps="key enter")
        settle()
        advanced = call("ui_state")
        check(advanced.get("full_screen") and advanced.get("selected") == 1,
              f"Enter advances to one listed item when already fullscreen ({advanced.get('selection')})")
        call("ui_input", steps="key escape")
        settle()
        windowed = call("ui_state")
        check(windowed.get("view") == "items" and windowed.get("selection") == advanced.get("selection"),
              "Escape preserves selection changes made in fullscreen")

        call("select", names=["photo.png"])
        call("ui_input", steps="key space")
        settle()
        still = call("ui_state")
        check(not still.get("full_screen") and [os.path.basename(p) for p in still.get("selection", [])] == ["photo.png"],
              "Space by itself neither advances a still nor enters fullscreen")
        call("command_run", command="view_fullscreen")
        call("command_run", command="search_related")
        settle()
        call("command_run", command="view_fullscreen")
        settle()
        check(call("ui_state").get("view") == "items", "leaving fullscreen after Related Items returns to Items")

        call("navigate", to=second_library)
        settle()
        for names in (["red.png", "green.png"], list(collage_colours)):
            call("select", names=names)
            call("ui_input", steps="key enter")
            idle = call("wait_until_idle", timeout_s=15, quiet_ms=500)
            current = call("ui_state")
            picture = session.call("screenshot", {"settle_s": 0})
            data = next((base64.b64decode(c["data"]) for c in picture.get("content", [])
                         if c.get("type") == "image"), b"")
            # A collage cell is the photo's thumbnail, as in C++, and lossy WebP moves a flat colour a few units.
            painted = [name for name in names if screenshot_has_photo_colour(data, bytes(collage_colours[name]),
                                                                             across=True, tolerance=8)]
            check(idle.get("idle") and current.get("full_screen") and
                  {os.path.basename(p) for p in current.get("selection", [])} == set(names) and
                  painted == names,
                  f"Enter shows all {len(names)} selected photos in fullscreen "
                  f"({painted if data else text_of(picture)})")
            call("ui_input", steps="key f11")
            settle()

        call("select", names=["angles.avi"])
        call("command_run", command="view_fullscreen")
        deadline = time.monotonic() + 5
        while True:
            nodes = call("snapshot", view="media").get("nodes", [])
            options = next((n for n in nodes if n.get("name") == "Playback Options"), None)
            slider = next((n for n in nodes if n.get("role") == "slider"), None)
            if options is not None and slider is not None:
                break
            assert time.monotonic() < deadline, "the fullscreen video transport did not appear"
            time.sleep(0.1)
        if call("ui_state").get("media", {}).get("playing"):
            call("ui_input", steps="key space")
            playback_state(False)
        call("act", view="media", id=slider["id"], action="set_value", value=500)

        def visible_angle(colour):
            deadline = time.monotonic() + 3
            while True:
                shot = session.call("screenshot", {"settle_s": 0})
                image = next((base64.b64decode(c["data"]) for c in shot.get("content", [])
                              if c.get("type") == "image"), b"")
                if screenshot_has_photo_colour(image, colour, across=True, all_rows=True):
                    return True
                if time.monotonic() >= deadline:
                    return False
                time.sleep(0.1)

        check(visible_angle(first_angle), "the paused fullscreen player paints the primary video track")
        call("act", view="media", id=options["id"], action="press")
        call("menu_respond", row="2. Alternate angle")
        check(visible_angle(second_angle), "Playback Options paints the selected alternate video track")
        switched = call("ui_state").get("media", {})
        check(switched.get("playing") is False and abs(switched.get("position", -1) - 2) < 0.15,
              f"switching the fullscreen video track preserves paused position ({switched})")

        def wait_caption(shown):
            deadline = time.monotonic() + 8
            while True:
                shot = session.call("screenshot", {"settle_s": 0})
                data = next(base64.b64decode(c["data"]) for c in shot["content"] if c["type"] == "image")
                width, height, channels, pixels = screenshot_pixels(data)
                angle_visible, caption_visible = False, False
                for y in range(height):
                    row = pixels[y * width * channels:(y + 1) * width * channels]
                    picture = [x for x in range(0, len(row), channels * 4) if row[x:x + 3] == second_angle]
                    if picture:
                        angle_visible = True
                        if any(min(row[x:x + 3]) > 210 for x in range(picture[0], picture[-1], channels)):
                            caption_visible = True
                            break
                media = call("ui_state").get("media", {})
                if (angle_visible and caption_visible == shown and media.get("playing") is False and
                        abs(media.get("position", -1) - 2) < 0.15):
                    return True
                if time.monotonic() >= deadline:
                    return False
                time.sleep(0.1)

        call("act", view="media", id=options["id"], action="press")
        tracks = call("ui_controls", scope="menu")["controls"]
        subtitle = next(row["label"] for row in tracks if row["label"].startswith("angles.en.srt"))
        call("menu_respond", row=subtitle)
        check(wait_caption(True), "a centred SubRip cue paints over the paused fullscreen video")
        call("act", view="media", id=options["id"], action="press")
        tracks = call("ui_controls", scope="menu")["controls"]
        check(any(row["label"] == subtitle and row.get("checked") for row in tracks),
              "Playback Options checks the active subtitle track")
        call("menu_respond", row="Off")
        check(wait_caption(False), "Subtitle Off clears the cue without seeking")
        call("command_run", command="view_fullscreen")

        call("navigate", to=collection)
        settle()
        call("select", names=["sound.wav"])
        settle()
        call("command_run", command="view_fullscreen")
        settle()
        initial = call("ui_state")
        assert initial.get("full_screen"), initial
        if initial.get("media", {}).get("playing"):
            call("ui_input", steps="key space")
            playback_state(False)
        slider = next((n for n in call("snapshot", view="media").get("nodes", []) if n.get("role") == "slider"), None)
        check(slider is not None, "fullscreen WAV exposes its playback timeline")
        unnamed = [n["id"] for n in call("snapshot", view="media").get("nodes", [])
                   if n.get("role") in ("button", "slider", "edit") and not n.get("name")]
        check(not unnamed, f"a screen reader has a name for every player control ({unnamed})")
        if slider is not None:
            call("act", view="media", id=slider["id"], action="set_value", value=400)
            settle()
            at = call("ui_state").get("media", {})
            check(at.get("playing") is False and abs(at.get("position", -1) - 4) < 0.15,
                  f"the fullscreen audio timeline seeks without resuming ({at})")
        call("ui_input", steps="key space")
        playing = playback_state(True)
        check(playing.get("playing") is True, f"Space plays the selected sound in fullscreen ({playing})")
        deadline = time.monotonic() + 3
        while True:
            spectrum = next((n.get("text", "") for n in call("snapshot", view="media").get("nodes", [])
                             if n.get("name") == "Audio spectrum"), "")
            active = spectrum.startswith("32 bars, peak ") and spectrum != "32 bars, peak 0"
            if active or time.monotonic() >= deadline:
                break
            time.sleep(0.1)
        has_audio = active
        if not active:
            options = next(n for n in call("snapshot", view="media")["nodes"] if n.get("name") == "Playback Options")
            call("act", view="media", id=options["id"], action="press")
            rows = call("ui_controls", scope="menu")["controls"]
            call("menu_respond", cancel=True)
            check(any(r.get("command") == "playback_repeat_none" for r in rows), "Playback Options exposes repeat choices")
            has_audio = any(r.get("command") == "menu_playback" for r in rows)
        if has_audio:
            check(active, f"fullscreen draws the active stereo spectrum ({spectrum})")
        else:
            check(spectrum == "32 bars, peak 0", f"silent spectrum without an audio endpoint ({spectrum})")
        call("ui_input", steps="key space")
        paused = playback_state(False)
        check(paused.get("playing") is False, f"Space pauses the selected sound in fullscreen ({paused})")
        control = "media/part/rating_control 1"
        controls = call("ui_controls", contains=control).get("controls", [])
        assert any(c["id"] == control for c in controls), "fullscreen rating control was not exposed"
        call("ui_act", id=control)
        settle()
        check(call("ui_state").get("full_screen") is True,
              "clicking a fullscreen WAV rating survives the replacement of its media controls")
        call("ui_act", id="media/part/items_dates_control")
        settle()
        check(call("ui_state").get("full_screen") is True,
              "the fullscreen WAV date control survives the search it opens")
        call("command_run", command="view_fullscreen")

        call("navigate", to=collection)
        call("command_run", command="tool_sync")
        call("task_set", fields={"Remote folder": remote})
        call("command_run", command="sync_analyze")
        settle()
        call("command_run", command="sync_run")
        idle = call("wait_until_idle", timeout_s=15, quiet_ms=0)
        sync = call("task_state", limit=1)
        check(idle.get("idle") is True and sync.get("running") is False,
              f"idle waits for Sync to finish, including publication ({idle}, running={sync.get('running')})")
        copied = os.path.join(remote, "photo.png")
        with open(path, "rb") as source, open(copied, "rb") as destination:
            check(source.read() == destination.read(), "Sync publishes the fixture file without altering its contents")

        call("command_run", command="view_items")
        call("resize_window", width=1600, height=1300)
        settle()
        wait_click(click_control(status_command("options")))
        settle()
        window = call("list_windows")["windows"][0]
        automatic = "Decided by each file's name"
        assert [library_type(row).get("text") for row in range(2)] == [automatic, automatic], \
            "two library rows are visible"
        assert call("search", query="nested.png")["total"] == 1
        call("ui_act", id="panel/check/Include subfolders", action="press")
        for row, count in ((1, 2), (0, 1)):
            x, y, width, height = library_type(row)["bounds"]
            point = f"point at {(x + width / 2) / window['width']} {(y + height / 2) / window['height']}"
            call("ui_input", steps=point + "\nclick")
            settle()
            call("ui_input", steps="key down\n" * count + "key enter")
        call("command_run", command="options_save")
        settle()
        deadline = time.monotonic() + 15
        while call("search", query="nested.png")["total"] != 0 and time.monotonic() < deadline:
            time.sleep(0.1)
        check(call("search", query="nested.png")["total"] == 0,
              "saving the collection removes the excluded subfolder from searches without restarting")
        call("command_run", command="options")
        settle()
        choices = [library_type(row).get("text") for row in range(2)]
        check(choices == ["Personal recordings", "Films and TV shows"],
              f"both independently chosen library types survive Save and reopening Options ({choices})")
        call("command_run", command="options_cancel")
        settle()
        selected = call("select", names=["sound.wav"])
        assert selected.get("selected") == 1 and "media" in selected, selected
        settle()
    except (AssertionError, KeyError, OSError, StopIteration, queue.Empty) as e:
        check(False, f"window lifetime workflow: {e}")
        traceback.print_exc()
    finally:
        code = session.close()
        check(code == 0, f"closing the input with the WAV selected ends the session cleanly ({code:#x})")
    return stderr_path


def screenshot_pixels(data):
    from mcp_client import _unfilter, png_chunks

    if not data.startswith(b"\x89PNG\r\n\x1a\n"):
        return 0, 0, 0, b""
    chunks = png_chunks(data)
    header = next(payload for kind, payload in chunks if kind == b"IHDR")
    width, height, depth, colour, _, _, interlace = struct.unpack(">IIBBBBB", header)
    if depth != 8 or colour not in (2, 6) or interlace:
        return 0, 0, 0, b""
    channels = 3 if colour == 2 else 4
    stride = width * channels
    pixels = _unfilter(zlib.decompress(b"".join(payload for kind, payload in chunks if kind == b"IDAT")),
                      height, stride, channels)
    return width, height, channels, pixels


def screenshot_has_photo_colour(data, expected, across=False, all_rows=False, tolerance=0):
    width, height, channels, pixels = screenshot_pixels(data)
    stride = width * channels
    left, right = (width // 20, width * 19 // 20) if across else (width * 3 // 5, width * 19 // 20)
    top, bottom = (0, height) if all_rows else (height // 8, height * 3 // 4)

    def matches_at(offset):
        if tolerance == 0:
            return pixels[offset:offset + 3] == expected
        return all(abs(pixels[offset + c] - expected[c]) <= tolerance for c in range(3))

    matches = sum(
        matches_at(offset)
        for y in range(top, bottom, 4)
        for offset in range(y * stride + left * channels, y * stride + right * channels, 4 * channels)
    )
    return matches > 30


def movie_panel(session, check):
    # The duration and caption used to share the same unnamed edit, so typing could target the wrong field.
    def fields():
        controls = session.call("ui_controls", {"scope": "panel"})["structuredContent"]["controls"]
        return {c["id"]: c.get("text", "") for c in controls if c["kind"] == "edit"}

    session.call("select", {"names": ["beach.png"]})
    opened = session.call("command_run", {"command": "tool_movie"})
    if opened.get("isError"):
        check(False, f"Movie opens with a photo selected ({text_of(opened)})")
        return
    session.call("wait_until_idle", {"timeout_s": 30})
    session.call("command_run", {"command": "tool_movie_add_text"})
    duration = "panel/edit/Shown for (seconds)"
    text = "panel/edit/Text"
    for target, value in [(text, "Summer trip"), (duration, "7.3")]:
        result = session.call("ui_act", {"id": target, "action": "type", "text": value})
        check(not result.get("isError"), f"Movie accepts input in {target}")
    session.call("ui_input", {"steps": "key enter"})
    session.call("ui_act", {"id": "view/content/movie", "action": "key", "key": "home"})
    check(fields().get(text) == "", "Home shows the photo's empty caption, not the title")
    session.call("ui_act", {"id": "view/content/movie", "action": "key", "key": "end"})
    edited = fields()
    check(edited.get(duration) == "7.3" and edited.get(text) == "Summer trip",
          f"Movie keeps duration and words separate after changing focus ({edited})")
    session.call("command_run", {"command": "view_close"})
    session.call("dialog_respond", {"cancel": True})
    check(session.call("ui_state")["structuredContent"].get("view") == "movie" and fields() == edited,
          "cancelling Close keeps the edited Movie timeline")
    session.call("command_run", {"command": "view_close"})
    session.call("dialog_respond", {"button": "Close without saving"})


def main(exe):
    failures = []
    checks = 0

    def check(condition, what):
        nonlocal checks
        checks += 1
        if not condition:
            failures.append(what)
            print(f"  FAIL  {what}")

    with tempfile.TemporaryDirectory(prefix="df-mcp-") as root:
        collection = os.path.join(root, "collection")
        os.makedirs(collection)
        gallery_colour = (222, 42, 168)
        # Explore counts dated items. A filesystem birth time is not available on every platform.
        write_png(os.path.join(collection, "beach.png"), xmp=taken("2020-07-03T10:00:00"), colour=gallery_colour)
        write_png(os.path.join(collection, "pompei.png"),
                  xmp=taken("2019-07-03T10:00:00", 40.75, 14.48, ("Pompei", "Campania", "Italy")))
        write_png(os.path.join(collection, "walk.png"), xmp=taken("2019-07-03T10:05:00"))
        project = os.path.join(root, "trip.dfv")
        with open(project, "w", encoding="utf-8") as f:
            f.write("t 3 'Hiking'\nt 2 'The End'\n")

        stderr_path = os.path.join(root, "stderr.txt")
        session = Session([exe, "-mcp", f"-profile:{os.path.join(root, 'profile')}", f"-collection:{collection}",
                           "-mcp-allow:capture"], stderr_path)

        try:
            legacy = session.request("initialize", {"protocolVersion": LEGACY, "capabilities": {},
                                                    "clientInfo": {"name": "smoke", "version": "1"}}, modern=False)
            check(legacy.get("result", {}).get("protocolVersion") == LEGACY, "initialize agrees the version asked for")
            check(legacy.get("result", {}).get("serverInfo", {}).get("name") == "Diffractor", "and names the server")

            discover = session.request("server/discover")
            check(MODERN in discover.get("result", {}).get("supportedVersions", []), "server/discover offers 2026-07-28")

            listed = session.request("tools/list").get("result", {})
            names = {t["name"] for t in listed.get("tools", [])}
            check({"status", "help", "movie_check", "search", "ui_state", "screenshot", "faces_state"} <= names,
                  "the tools offered")
            check("movie_render" not in names and "ui_input" not in names and "faces_data" not in names and
                  "import_files" not in names, "and write's withheld without write")

            status = session.call("status").get("structuredContent", {})
            window = status.get("window", {})
            check(window.get("presence") == "none" and window.get("made") is False, "no window until a tool needs one")
            check(any(w.get("tool") == "movie_render" for w in status.get("withheld", [])), "status says what it withholds")

            unstarted = session.call("wait_until_idle", {"timeout_ms": 1, "quiet_ms": 0}).get("structuredContent", {})
            unmade = session.call("status").get("structuredContent", {}).get("window", {})
            check(unstarted.get("idle") is False and "loading the index" in unstarted.get("busy", []) and
                  unmade.get("made") is False,
                  f"waiting before startup reports the unloaded index without a window ({unstarted})")

            checked = session.call("movie_check", {"projects": project}).get("structuredContent", {})
            outcomes = [p.get("outcome") for p in checked.get("projects", [])]
            check(outcomes == ["ready"], f"a project of text screens is ready to render ({outcomes})")

            found = session.call("search", {"query": "@photo"}).get("structuredContent", {})
            paths = [i.get("path", "") for i in found.get("items", [])]
            check(found.get("total") == 3 and any(p.endswith("beach.png") for p in paths),
                  f"search makes the window, loads the index and finds the collection's photos ({paths})")

            made = session.call("status").get("structuredContent", {}).get("window", {})
            check(made.get("made") is True, "the window is made, out of sight")

            idle = session.call("wait_until_idle", {"timeout_s": 90}, timeout=120).get("structuredContent", {})
            check(idle.get("idle") is True, f"and settles ({idle.get('busy')})")

            shown = session.call("ui_state").get("structuredContent", {})
            check(shown.get("view") == "items" and not shown.get("dialogs"), "ui_state shows the items view")

            controls = session.call("ui_controls").get("structuredContent", {}).get("controls", [])
            check(any(c["id"] == "title/edit/address" for c in controls) and
                  any(c.get("command") == "menu_main" for c in controls),
                  f"ui_controls lists the bars' boxes and buttons, with the commands they run ({len(controls)})")
            opened = session.call("command_run", {"command": "menu_main"}).get("structuredContent", {})
            rows = [r.get("command") for r in ((opened.get("menu") or {}).get("levels") or [{}])[0].get("rows", [])]
            check(opened.get("state") == "waiting_for_dialog" and "tool_import" in rows,
                  f"command_run opens a command's menu, and answers with its rows ({rows[:4]})")
            listed = session.call("ui_controls", {"scope": "menu"}).get("structuredContent", {}).get("controls", [])
            cancelled = session.call("menu_respond", {"cancel": True}).get("structuredContent", {})
            covered = session.call("coverage").get("structuredContent", {}).get("commands", {}).get("run", [])
            check(any(c["id"] == "menu/item/Import" for c in listed) and cancelled.get("menu") is None and
                  any(c.get("name") == "menu_main" and c.get("menus") == 1 for c in covered),
                  "ui_controls lists the menu's rows, menu_respond cancels it, and coverage counts it opened")

            picture = session.call("screenshot", {"settle_s": 5})
            images = [c for c in picture.get("content", []) if c.get("type") == "image"]
            data = base64.b64decode(images[0]["data"]) if images else b""
            check(images and images[0].get("mimeType") == "image/png" and data.startswith(b"\x89PNG"),
                  "screenshot returns the window as a PNG, though it is out of sight")
            size = picture.get("structuredContent", {})
            check(size.get("width", 0) > 200 and size.get("height", 0) > 200, f"at the window's size ({size})")
            check(screenshot_has_photo_colour(data, bytes(gallery_colour)),
                  "the Items gallery paints the photo, not just an empty tile")
            gallery = session.call("snapshot", {"view": "items"}).get("structuredContent", {}).get("nodes", [])
            check(any(node.get("role") == "list_item" and node.get("name") == "beach.png" for node in gallery),
                  "the gallery title is the filename even on a photo without a metadata title")
            render = session.call("diagnostics").get("structuredContent", {}).get("render", {})
            paints = render.get("ui", {}).get("paints", 0)
            check(paints > 0, f"diagnostics counts the window's paints ({paints}, {render.get('renderer')})")

            def title_layout():
                controls = session.call("ui_controls", {"scope": "title"}).get("structuredContent", {}).get("controls", [])
                return {c.get("command", c["id"]): c["bounds"] for c in controls}

            original_window = session.call("window").get("structuredContent", {})
            session.call("window", {"width": 1600, "height": 950})
            toolbar = title_layout()
            wide = session.call("window")["structuredContent"]
            scale = toolbar["browse_back"][2] / 32

            def next_to(left, right, gap=8):
                return bool(left and right and 0 <= right[0] - (left[0] + left[2]) <= round(gap * scale) + 1)

            address = toolbar.get("title/edit/address")
            check(next_to(toolbar.get("refresh"), address) and next_to(address, toolbar.get("favorite")),
                  f"the two wide navigation groups flank the address box without flexible gaps ({toolbar})")
            check(address and abs(address[0] + address[2] / 2 - wide["width"] / 2) <= 20 * scale,
                  f"the address stays centered inside the wide window ({address})")
            check(next_to(toolbar.get("explore"), toolbar.get("faces"), 4) and
                  next_to(toolbar.get("faces"), toolbar.get("menu_main"), 4) and
                  next_to(toolbar.get("browse_back"), toolbar.get("browse_forward"), 4),
                  "wide Items keeps contiguous history and destination buttons")
            session.call("window", {"width": 750, "height": 690})
            narrow = title_layout()
            address = narrow.get("title/edit/address")
            check(address and address[2] >= 120 * scale and "explore" in narrow and
                  "browse_back" in narrow and "exit" in narrow and "faces" not in narrow,
                  f"a narrow Items window drops Faces while keeping Explore, Back, address, menu and window buttons ({narrow})")
            session.call("window", {"width": 640, "height": 690})
            compact = title_layout()
            address = compact.get("title/edit/address")
            check(address and address[2] >= 120 * scale and
                  next_to(compact.get("favorite"), compact.get("menu_main"), 4) and
                  "explore" not in compact and "faces" not in compact and
                  "browse_previous_folder" not in compact and "browse_back" in compact and "exit" in compact,
                  f"a smaller window drops the destination and folder-step buttons ({compact})")
            session.call("window", {"width": 1600, "height": 950})
            check(title_layout().get("explore") == toolbar.get("explore") and "explore" in toolbar,
                  "widening Items restores the destination group to its original location")
            session.call("window", {k: round(original_window[k] / scale) for k in ("width", "height")})
            for view in ("explore", "faces"):
                session.call("command_run", {"command": view})
                if view == "explore":
                    session.call("command_run", {"command": "explore_places"})
                    session.call("wait_until_idle", {"timeout_s": 60}, timeout=90)
                visible = session.call("ui_controls").get("structuredContent", {}).get("controls", [])
                buttons = sorted((c for c in visible if c["scope"] == "title" and c["kind"] == "button"),
                                 key=lambda c: c["bounds"][0])
                check([c.get("command") for c in buttons] in
                      (["view_maximize", "view_close"], ["view_restore", "view_close"])
                      and buttons[0]["bounds"][0] > size["width"] / 2
                      and next_to(buttons[0]["bounds"], buttons[1]["bounds"], 2)
                      and not any(c["id"] == "title/edit/address" for c in visible),
                      f"the right-hand {view} toolbar offers Close instead of history buttons")
                if view == "explore":
                    deadline = time.monotonic() + 10
                    while True:
                        status = session.call("snapshot", {"view": "status"}).get("structuredContent", {})
                        names = [node["name"] for node in status.get("nodes", [])]
                        if any(name.startswith("3 items") for name in names) or time.monotonic() >= deadline:
                            break
                        time.sleep(0.1)
                    check(any(name.startswith("3 items") for name in names),
                          f"Explore paints its canvas and shows the collection count ({names})")
                    zoom = {c.get("command"): c for c in visible if c["scope"] == "status"}
                    check(all(zoom.get(name, {}).get("enabled") and zoom[name]["bounds"][0] < size["width"] / 2
                              for name in ("view_zoom_in", "view_zoom_out")), "Explore zoom is under the globe")
                    for name in ("view_zoom_in", "view_zoom_out"):
                        check(not session.call("command_run", {"command": name}).get("isError"),
                              f"{name} runs in Explore")
                session.call("command_run", {"command": "view_close"})

            session.call("command_run", {"command": "tool_sync"})
            task = session.call("task_state").get("structuredContent", {})
            fields = {f.get("label"): f for f in task.get("panel", {}).get("fields", [])}
            needs = {c.get("name"): c.get("needs") for c in task.get("commands", [])}
            check(task.get("view") == "sync" and "Remote folder" in fields and needs.get("sync_run") == "write",
                  f"task_state reads Sync's panel, its fields by their headings and its commands ({list(fields)})")

            remote = os.path.join(root, "remote")
            os.makedirs(remote)
            wrong = session.call("task_set", {"fields": {"Nowhere": remote}})
            check(wrong.get("isError") is True and "Nothing was changed" in text_of(wrong),
                  "task_set changes nothing when a name is wrong")

            session.call("task_set", {"fields": {"Remote folder": remote}})
            session.call("command_run", {"command": "sync_analyze"})
            session.call("wait_until_idle", {"timeout_s": 60}, timeout=90)
            review = session.call("task_state", {"contains": "copy", "column": "Action"}).get(
                "structuredContent", {}).get("review", {})
            rows = review.get("items", [])
            expected = os.path.join(remote, "beach.png").lower()
            check(review.get("matching") == 3 and expected in [row[-1].lower() for row in rows],
                  f"task_set fills the panel, and analyzing reviews the copies Sync would make ({rows})")

            run = session.call("command_run", {"command": "sync_run"})
            check(run.get("isError") is True and not os.listdir(remote), "and running it needs write")

            session.call("command_run", {"command": "view_close"})

            session.call("command_run", {"command": "tool_import"})
            session.call("wait_until_idle", {"timeout_s": 60}, timeout=90)
            chosen = text_of(session.call("task_set", {"checks": {"Other folder": True, "Replace": True}}))
            check("[x] Other folder" in chosen and "[x] Replace" in chosen and "[ ] Block run" in chosen,
                  "task_set chooses the radio button it names, in a group and in a row of its own")
            session.call("command_run", {"command": "view_close"})

            pair = ["beach.png", "walk.png"]
            counts = [session.call("select", {"names": pair}).get("structuredContent", {}).get("selected")
                      for _ in range(2)]
            check(counts == [2, 2], f"selecting what is already selected keeps all of it selected ({counts})")
            session.call("wait_until_idle", {"timeout_s": 15})
            gallery = session.call("snapshot", {"view": "items"}).get("structuredContent", {}).get("nodes", [])
            headers = {n.get("name") for n in gallery if n.get("role") == "column_header"}
            check({"A", "B"} <= headers, f"comparison exposes both property columns ({headers})")
            name_row = next((n for n in gallery if n["role"] == "row" and n["name"] == "Name"), {})
            check(all(name in name_row.get("text", "") for name in pair) and
                  not any("//" in n["name"] for n in gallery if n["role"] == "row"),
                  f"comparison lists both filenames under display-ready labels ({name_row})")
            session.call("select", {"names": ["beach.png"]})
            session.call("command_run", {"command": "tool_adjust_date"})
            panel = session.call("task_state").get("structuredContent", {}).get("panel", {})
            dates = [f.get("label") for f in panel.get("fields", []) if f.get("kind") == "date"]
            adjusted = session.call("task_set", {"fields": {dates[0]: "1985-07-14 10:30:00"}} if dates else {})
            review = adjusted.get("structuredContent", {}).get("review", {})
            after = review.get("items", [])
            check(after and len(after[0]) == len(review.get("columns", [])) and len(after[0]) == 4 and
                  "1985" in after[0][2], f"the review shows the edited date in its column ({after})")

            session.call("command_run", {"command": "view_close"})
            session.call("select", {"names": ["beach.png"]})
            session.call("command_run", {"command": "tool_convert"})
            converted = os.path.join(root, "converted")
            planned = session.call("task_set", {"fields": {"Destination folder": converted}}).get(
                "structuredContent", {})
            destinations = [row[1].lower() for row in planned.get("review", {}).get("items", [])]
            runnable = {c.get("name"): c.get("enabled") for c in planned.get("commands", [])}
            check(destinations == [os.path.join(converted, "beach.jpg").lower()] and runnable.get("tool_run") is True,
                  f"task_set answers once Convert has planned for the folder typed in ({destinations}, {runnable})")

            # A check box enables the field beneath it, or shows it, and the one call sets both.
            limited = session.call("task_set", {
                "checks": {"Limit output to a maximum dimension (in pixels).": True},
                "fields": {"Limit output to a maximum dimension (in pixels)": "16"}})
            changes = [row[2] for row in limited.get("structuredContent", {}).get("review", {}).get("items", [])]
            check(not limited.get("isError") and len(changes) == 1 and "16x12" in changes[0],
                  f"task_set fills in a field the check box it sets enables ({changes or text_of(limited)})")

            session.call("command_run", {"command": "view_close"})
            session.call("select", {"names": ["beach.png"]})
            session.call("command_run", {"command": "tool_edit_metadata"})
            titled = session.call("task_set", {"fields": {"Title": "Hiking"}})
            check("beach.png" in titled.get("structuredContent", {}).get("status", ""),
                  "the single-item metadata review names its target")
            panel = titled.get("structuredContent", {}).get("panel", {})
            titles = [f.get("text") for f in panel.get("fields", []) if f.get("label") == "Title"]
            ticked = [c.get("text") for c in panel.get("checks", []) if c.get("checked")]
            check(not titled.get("isError") and titles == ["Hiking"] and ticked == ["Title"],
                  f"Edit metadata shows its fields unticked, and typing into one ticks it ({titles}, {ticked})")

            session.call("command_run", {"command": "view_close"})
            suggested = session.call("location_suggest", {"query": "without:location"}).get("structuredContent", {})
            groups = suggested.get("groups", [])
            lent = groups[0] if len(groups) == 1 else {}
            walks = [i.get("path", "") for i in lent.get("items", [])]
            gaps = [i.get("gap_s") for i in lent.get("items", [])]
            check(lent.get("located", {}).get("path", "").endswith("pompei.png") and
                  [os.path.basename(p) for p in walks] == ["walk.png"] and gaps == [-300],
                  f"location_suggest finds the photo with a place taken five minutes before the walk ({groups})")

            session.call("navigate", {"to": lent.get("search", "")})
            chosen = session.call("select", {"names": walks}).get("structuredContent", {})
            session.call("command_run", {"command": "tool_locate"})
            proposed = session.call("task_state").get("structuredContent", {})
            check(chosen.get("not_shown") == [] and proposed.get("view") == "locate" and
                  proposed.get("status", "").startswith("40.75"),
                  f"selected by path in the group's search, Locate proposes that place ({proposed.get('status')})")

            session.call("command_run", {"command": "view_close"})
            session.call("navigate", {"to": collection})
            session.call("wait_until_idle", {"timeout_s": 60}, timeout=90)
            edit_selection = session.call("select", {"names": ["beach.png"]}).get("structuredContent", {})
            session.call("wait_until_idle", {"timeout_s": 60}, timeout=90)
            open_edit = session.call("command_run", {"command": "tool_edit"})
            edit_opened = edit_selection.get("selected") == 1 and not open_edit.get("isError")
            required_sliders = {"Straighten", "Vibrance", "Brightness"}
            # The adjustment rows appear once the photo has loaded for editing, which a busy machine can take a while over,
            # so the panel is read until they are there, for at most 30 seconds.
            sliders = set()
            if edit_opened:
                for _ in range(150):
                    edit_panel = session.call("task_state").get("structuredContent", {}).get("panel", {})
                    sliders = {f.get("label") for f in edit_panel.get("fields", []) if f.get("kind") == "slider"}
                    if required_sliders <= sliders:
                        break
                    time.sleep(0.2)
            check(edit_opened and required_sliders <= sliders,
                  f"Edit exposes sliders named by their label or heading (selected={edit_selection.get('selected')}, "
                  f"command={text_of(open_edit)!r}, labels={sorted(sliders)})")

            refused = session.call("help", {"topic": "nonsense"})
            check(refused.get("isError") is True, "an argument the schema refuses is the tool's error to report")

            unknown = session.request("tools/call", {"name": "movie_render", "arguments": {"projects": project}})
            check("error" in unknown, "a withheld tool cannot be called")

            check(not session.stray, f"nothing but the protocol on stdout ({session.stray[:3]})")
        except (AssertionError, queue.Empty) as e:
            failures.append(str(e) or type(e).__name__)
            print(f"  FAIL  {e}")
        finally:
            try:
                code = session.close()
                check(code == 0, f"the end of input ends the session ({code})")
            except subprocess.TimeoutExpired:
                session.process.kill()
                check(False, "the end of input ends the session")

        # A session that may write, in the same collection with a photo large enough that showing it takes a moment:
        # the window is busy until it is shown, and what a task writes is read back from the file.
        large_colour = (17, 103, 213)
        write_large_png(os.path.join(collection, "large.png"), 6144, 4096, large_colour)
        outside = os.path.join(root, "outside")
        nested = os.path.join(outside, "nested")
        os.makedirs(nested)
        writer_stderr_path = os.path.join(root, "writer-stderr.txt")
        writer = Session([exe, "-mcp", f"-profile:{os.path.join(root, 'profile')}", f"-collection:{collection}",
                          "-mcp-allow:write,capture"], writer_stderr_path)

        try:
            writer.call("navigate", {"to": nested})
            writer.call("wait_until_idle", {"timeout_s": 30})
            up = writer.call("ui_act", {"id": "title/button/Parent"})
            idle = writer.call("wait_until_idle", {"timeout_s": 5}).get("structuredContent", {})
            parent = writer.call("ui_state").get("structuredContent", {})
            check(not up.get("isError") and idle.get("idle") and
                  os.path.normcase(os.path.normpath(parent.get("search", ""))) == os.path.normcase(outside) and
                  [os.path.basename(p) for p in parent.get("selection", [])] == ["nested"],
                  f"Parent publishes the parent listing, selects the folder left and settles ({parent})")

            # The batch renderer must keep the parsed text and caption alive until the export is finished.
            photo = os.path.join(nested, "frame.png")
            write_png(photo, 320, 240)
            captioned = os.path.join(nested, "preview.dfv")
            # Different sizes force the renderer to resize a decoded PNG, not just copy its pixels.
            write_png(os.path.join(nested, "larger.png"), 480, 360)
            source = b"t 0.5 'Movie smoke test'\nc -1 frame.png 'Still image'\nc -1 larger.png\n"
            with open(captioned, "wb") as f:
                f.write(source)
            parameters = {"projects": captioned, "wait_s": 90}
            render = writer.call("movie_render", parameters, timeout=120)
            if sys.platform == "win32" and "this system has no movie encoder" in text_of(render):
                print("  SKIP  batch movie export: this system has no movie encoder")
            else:
                outputs = render.get("structuredContent", {}).get("projects", [])
                video = os.path.join(nested, "preview.mp4")
                rendered = not render.get("isError") and [p.get("outcome") for p in outputs] == ["rendered"]
                check(rendered and os.path.isfile(video),
                      f"batch Movie renders a text screen followed by a captioned photo ({text_of(render)})")
                if rendered and os.path.isfile(video):
                    with open(video, "rb") as f:
                        movie = f.read()
                    retry = writer.call("movie_render", parameters, timeout=120)
                    outputs = retry.get("structuredContent", {}).get("projects", [])
                    with open(video, "rb") as f:
                        check(movie[4:8] == b"ftyp" and [p.get("outcome") for p in outputs] == ["skipped"] and
                              f.read() == movie, "batch Movie writes an MP4 and leaves it unchanged on a second render")
                with open(captioned, "rb") as f:
                    check(f.read() == source, "batch Movie leaves the source project unchanged")

            writer.call("navigate", {"to": collection})
            writer.call("wait_until_idle", {"timeout_s": 120}, timeout=150)

            movie_panel(writer, check)
            writer.call("select", {"names": ["walk.png"]})
            writer.call("command_run", {"command": "tool_locate"})
            nearby = writer.call("ui_act", {"id": "panel/link/Places from nearby photos", "action": "press"})
            check(not nearby.get("isError"), f"Locate starts reviewing nearby photos ({text_of(nearby)})")
            for _ in range(300):
                review = writer.call("task_state").get("structuredContent", {})
                status = review.get("status", "")
                if status == "1 group":
                    break
                time.sleep(0.2)
            else:
                check(False, f"Locate finds the photo taken five minutes earlier ({status})")
            groups = review.get("panel", {}).get("checks", [])
            check(any("Pompei" in c.get("text", "") for c in groups),
                  f"Locate names the nearby group at the source coordinates ({groups})")
            writer.call("command_run", {"command": "view_close"})

            writer.call("select", {"names": ["beach.png"]})
            tags = writer.call("command_run", {"command": "tool_tag"})
            check(not tags.get("isError") and writer.call("ui_state")["structuredContent"].get("view") == "tags",
                  "the first opening of the Tags task initializes its controls and vocabulary")
            writer.call("command_run", {"command": "view_close"})
            rename = writer.call("command_run", {"command": "tool_rename"})
            check(not rename.get("isError") and writer.call("ui_state")["structuredContent"].get("dialogs"),
                  "Rename reads the selected item and opens its dialog")
            writer.call("dialog_respond", {"cancel": True})

            original = writer.call("list_windows")["structuredContent"]["windows"][0]
            writer.call("resize_window", {"width": 1600, "height": 1000})
            writer.call("wait_until_idle", {"timeout_s": 60}, timeout=90)
            window = writer.call("list_windows")["structuredContent"]["windows"][0]

            def metadata_checks():
                controls = writer.call("ui_controls", {"scope": "panel"})["structuredContent"]["controls"]
                return {c["label"]: c for c in controls if c["kind"] == "check"}

            targets = {"beach.png", "walk.png"}
            writer.call("select", {"names": sorted(targets)})
            writer.call("command_run", {"command": "tool_edit_metadata"})
            wide = metadata_checks()
            task = writer.call("task_state")["structuredContent"]
            reviewed = {os.path.basename(row[0]) for row in task["review"]["items"]}
            check(reviewed == targets and "2 items" in task["status"],
                  f"Metadata summarizes the two selected edit targets ({task['status']}; {reviewed})")
            title, album = (wide.get(label, {}).get("bounds") for label in ("Title", "Album"))
            # The task keeps a 360-DIP tools pane even in a wide window. Drag the upper rail
            # beside the pane's two 8-DIP insets to make room for two 240-DIP cards.
            if title and album and (title[0] == album[0] or not album[2]):
                edge = title[0] - 16
                width = edge + 360
                writer.call("ui_input", {"steps": f"point at {(edge - 8) / width} 0.25\ndrag at 0.40 0.25"})
                writer.call("wait_until_idle", {"timeout_s": 60}, timeout=90)
                wide = metadata_checks()
                title, album = (wide.get(label, {}).get("bounds") for label in ("Title", "Album"))
            check(title and album and title[0] < album[0] and title[1] == album[1],
                  f"wide Metadata aligns the Title and Album cards side by side ({title}, {album})")
            writer.call("resize_window", {"width": 720, "height": 1000})
            writer.call("wait_until_idle", {"timeout_s": 60}, timeout=90)
            narrow_window = writer.call("list_windows")["structuredContent"]["windows"][0]
            narrow = metadata_checks()
            narrow_title = narrow.get("Title", {}).get("bounds")
            # On a scaled desktop Album can start below the scroll viewport.
            # Scroll to Album and compare with Title's position before scrolling.
            for _ in range(6):
                top = narrow.get("Title", {})
                bounds = top.get("bounds")
                if not narrow.get("Album", {}).get("scrolled_away") or top.get("scrolled_away") or not bounds:
                    break
                x, y, w, h = bounds
                point = f"point at {(x + w / 2) / narrow_window['width']} {(y + h / 2) / narrow_window['height']}"
                moved = writer.call("ui_input", {"steps": point + "\nwheel down 1"})
                if moved.get("isError"):
                    break
                writer.call("wait_until_idle", {"timeout_s": 60}, timeout=90)
                narrow = metadata_checks()
            if narrow.get("Album", {}).get("scrolled_away"):
                revealed = writer.call("ui_act", {"id": narrow["Album"]["id"], "action": "focus"})
                check(not revealed.get("isError"), f"narrow Metadata reveals Album ({text_of(revealed)})")
                writer.call("wait_until_idle", {"timeout_s": 60}, timeout=90)
                narrow = metadata_checks()
            title, album = (narrow.get(label, {}).get("bounds") for label in ("Title", "Album"))
            visible = [c["bounds"] for c in narrow.values() if not c.get("scrolled_away")]
            check(wide.keys() == narrow.keys() and narrow_title and album and narrow_title[2] > 0 and album[2] > 0 and
                  narrow_title[0] == album[0] and narrow_title[1] < album[1] and
                  all(0 <= x < x + w <= narrow_window["width"] for x, _, w, _ in visible),
                  f"narrow Metadata stacks the cards without hiding any fields ({narrow_title}, {album})")
            writer.call("command_run", {"command": "view_close"})
            writer.call("resize_window", {"width": 1600, "height": 1000})
            writer.call("wait_until_idle", {"timeout_s": 60}, timeout=90)
            writer.call("command_run", {"command": "select_nothing"})

            listing = writer.call("ui_state")["structuredContent"]["items"]
            ordered_photos = [os.path.basename(path) for path in listing if path.endswith(".png")]
            check(len(ordered_photos) >= 3, "the selection fixture shows three gallery photos")
            if len(ordered_photos) >= 3:
                first, middle, last = ordered_photos[:3]
                clicked = writer.call("ui_input", {"steps": f"point tile '{last}'\nclick\nclick ctrl"
                                                            f"\npoint tile '{first}'\nclick shift"
                                                            f"\npoint tile '{middle}'\nclick shift"})
                job = clicked.get("structuredContent", {}).get("job")
                if job:
                    clicked = writer.call("job_wait", {"job": job, "wait_s": 15})
                selected_paths = writer.call("ui_state")["structuredContent"]["selection"]
                selected_tiles = {os.path.basename(path) for path in selected_paths}
                check(not clicked.get("isError") and selected_tiles == {middle, last},
                      f"repeated reverse ranges keep the Ctrl-deselected tile as the anchor "
                      f"({selected_tiles}; {text_of(clicked)})")
                writer.call("command_run", {"command": "select_nothing"})

            def recent_favorite():
                controls = writer.call("ui_controls", {"scope": "sidebar", "contains": "Last 7 days"})
                return next((c for c in controls.get("structuredContent", {}).get("controls", [])
                             if c["id"] == "sidebar/row/Last 7 days"), {})

            favorite = recent_favorite()
            bounds = favorite.get("bounds")
            check(bounds and not favorite.get("scrolled_away"), "the recent favorite is visible before clicking")
            if bounds and not favorite.get("scrolled_away"):
                x, y, width, height = bounds
                point = f"point at {(x + width / 2) / window['width']} {(y + height / 2) / window['height']}"
                clicked = writer.call("ui_input", {"steps": point + "\nclick"})
                writer.call("wait_until_idle", {"timeout_s": 60}, timeout=90)
                search = writer.call("ui_state").get("structuredContent", {}).get("search")
                check(not clicked.get("isError") and search == "age:7" and recent_favorite().get("selected"),
                      f"clicking the visible recent favorite opens and selects that row "
                      f"({search}, bounds {bounds}, input {clicked.get('structuredContent')})")

            writer.call("navigate", {"to": collection})
            writer.call("wait_until_idle", {"timeout_s": 60}, timeout=90)
            sidebar = writer.call("ui_controls", {"scope": "sidebar"})
            globe = next((c for c in sidebar["structuredContent"]["controls"] if c["id"] == "sidebar/canvas/map"), {})
            if globe.get("bounds") and not globe.get("scrolled_away"):
                clicked = writer.call("ui_input", {"steps": "point map\nclick"})
                writer.call("wait_until_idle", {"timeout_s": 60}, timeout=90)
                search = writer.call("ui_state").get("structuredContent", {}).get("search", "")
                check(not clicked.get("isError") and search.startswith("loc:40.75,14.48,"),
                      f"clicking the collection's centered globe marker searches its location ({search})")
                writer.call("navigate", {"to": collection})
                writer.call("wait_until_idle", {"timeout_s": 60}, timeout=90)

                x, y, width, height = globe["bounds"]
                target = f"at {(x + width * 0.75) / window['width']} {(y + height * 0.45) / window['height']}"
                turned = writer.call("ui_input", {"steps": f"point map\ndrag {target}"})
                current = writer.call("ui_state").get("structuredContent", {})
                check(not turned.get("isError") and turned.get("structuredContent", {}).get("missed") == 0 and
                      os.path.normcase(current.get("search", "")) == os.path.normcase(collection),
                      f"dragging the globe is handled without opening a search ({text_of(turned)})")
            else:
                check(False, f"the globe is visible before dragging ({globe})")

            def click_location_fact(label):
                writer.call("select", {"names": ["pompei.png"]})
                writer.call("wait_until_idle", {"timeout_s": 60}, timeout=90)
                facts = writer.call("ui_controls", {"scope": "view", "contains": label})
                location = next((c for c in facts.get("structuredContent", {}).get("controls", [])
                                 if c["kind"] == "link" and c["label"] == label and not c.get("scrolled_away")), {})
                if not location.get("bounds"):
                    return {}
                x, y, width, height = location["bounds"]
                point = f"at {(x + width / 2) / window['width']} {(y + height / 2) / window['height']}"
                clicked = writer.call("ui_input", {"steps": f"point {point}\nclick"})
                writer.call("wait_until_idle", {"timeout_s": 60}, timeout=90)
                return {} if clicked.get("isError") else writer.call("ui_state").get("structuredContent", {})

            for label, query in (("Place", "place:pompei"), ("State", "state:campania"), ("Country", "country:italy")):
                search = click_location_fact(label).get("search", "")
                check(search.lower() == query, f"clicking the selected photo's {label} searches its scope ({search})")
                writer.call("navigate", {"to": collection})
                writer.call("wait_until_idle", {"timeout_s": 60}, timeout=90)

            for label, view in (("Add location", "locate"), ("Show in Explore", "explore")):
                reached = click_location_fact(label).get("view", "")
                check(reached == view, f"clicking {label} reaches {view} ({reached})")
                if reached == view:
                    writer.call("command_run", {"command": "view_close"})
                    writer.call("wait_until_idle", {"timeout_s": 60}, timeout=90)

            writer.call("resize_window", {"width": 1415, "height": 440})
            writer.call("wait_until_idle", {"timeout_s": 60}, timeout=90)

            def sidebar_offset():
                nodes = writer.call("snapshot", {"view": "sidebar"})["structuredContent"]["nodes"]
                return next((node["value"] for node in nodes if node["role"] == "scroll_pane"), None)

            before = sidebar_offset()
            scrolled = writer.call("ui_input", {"steps": "point types\nwheel down 1"})
            writer.call("wait_until_idle", {"timeout_s": 60}, timeout=90)
            after = sidebar_offset()
            check(not scrolled.get("isError") and before is not None and after is not None and after > before,
                  f"wheel input is reported and scrolls the combined sidebar rail ({before} -> {after}; "
                  f"{text_of(scrolled)})")

            def items_bounds():
                controls = writer.call("ui_controls", {"scope": "view", "contains": "view/content/items"})
                return controls["structuredContent"]["controls"][0]["bounds"]

            short_window = writer.call("list_windows")["structuredContent"]["windows"][0]
            x, y, width, height = items_bounds()
            # The Items region fills the space to the right of the rail. Its bounds are in DIPs.
            right = x + width
            bottom = short_window["height"] * right / short_window["width"]

            def point(px, py):
                return f"at {px / right} {py / bottom}"

            def rail_drag(start, end):
                drag = writer.call("ui_input", {"steps": f"point {point(*start)}\ndrag {point(*end)}"})
                writer.call("wait_until_idle", {"timeout_s": 60}, timeout=90)
                return drag.get("structuredContent", {}).get("missed") == 0 and not drag.get("isError")

            upper = y + height / 4
            reset = f"point {point(x / 2, upper)}\nwheel up 12"
            writer.call("ui_input", {"steps": reset})
            writer.call("wait_until_idle", {"timeout_s": 60}, timeout=90)
            top = sidebar_offset()
            dragged = rail_drag((x - 8, upper), (x + 40, upper))
            wider = items_bounds()[0]
            offset = sidebar_offset()
            check(dragged and wider >= x + 40 and top == 0 and offset == top,
                  f"the upper rail resizes without scrolling (edge {x} -> {wider}; offset {top} -> {offset})")
            if wider != x:
                rail_drag((wider - 8, upper), (x - 8, upper))

            restored = items_bounds()[0]
            top = sidebar_offset()
            paged = writer.call("ui_input", {"steps": f"point {point(restored - 6, y + height * 0.95)}\nclick"})
            writer.call("wait_until_idle", {"timeout_s": 60}, timeout=90)
            offset = sidebar_offset()
            stationary = items_bounds()[0]
            check(not paged.get("isError") and restored == x and top == 0 and offset is not None and
                  offset > top and stationary == restored,
                  f"the lower rail pages without resizing (edge {restored} -> {stationary}; offset {top} -> {offset})")

            writer.call("resize_window", {k: original[k] for k in ("width", "height")})
            writer.call("wait_until_idle", {"timeout_s": 60}, timeout=90)

            def option_control(label, kind=None):
                result = writer.call("ui_controls", {"scope": "panel", "contains": label})
                return next((c for c in result.get("structuredContent", {}).get("controls", [])
                             if c["label"].startswith(label) and (kind is None or c["kind"] == kind)), {})

            def revealed_option(args):
                control = option_control(*args)
                if control.get("scrolled_away"):
                    writer.call("ui_act", {"id": control["id"], "action": "focus"})
                    writer.call("wait_until_idle", {"timeout_s": 60}, timeout=90)
                    control = option_control(*args)
                return control

            def options_resize(width):
                writer.call("resize_window", {"width": width, "height": 1000})
                writer.call("wait_until_idle", {"timeout_s": 60}, timeout=90)
                return writer.call("list_windows")["structuredContent"]["windows"][0]

            wide_window = options_resize(1600)
            writer.call("command_run", {"command": "options"})
            collection_controls = (("More information about collection", None), ("Other folders", "edit"),
                                   ("Read .nfo metadata", "check"))
            wide = [revealed_option(args).get("bounds") for args in collection_controls]
            if wide_window["width"] >= 1240:
                check(all(wide) and wide[0][0] < wide[1][0] == wide[2][0] and
                      wide[2][1] > wide[1][1],
                      f"wide Options places the Collection cards in two weighted columns ({wide})")
            else:
                check(all(wide) and wide[0][0] < wide[1][0] == wide[2][0] and wide[2][1] > wide[1][1],
                      f"screen-limited Options keeps the Collection cards in two weighted columns ({wide})")
            narrow_window = options_resize(720)
            narrow_top, narrow_middle, narrow_bottom = (
                revealed_option(args).get("bounds") for args in collection_controls)
            check(all((narrow_top, narrow_middle, narrow_bottom)) and
                  narrow_top[0] == narrow_middle[0] == narrow_bottom[0] and
                  all(x >= 0 and x + w <= narrow_window["width"]
                      for x, _, w, _ in (narrow_top, narrow_middle, narrow_bottom)),
                  f"narrow Options wraps the cards into one column without horizontal clipping "
                  f"({narrow_top}, {narrow_middle}, {narrow_bottom})")
            writer.call("command_run", {"command": "options_cancel"})
            writer.call("command_run", {"command": "options_sidebar"})
            # The Sidebar jump runs on a view timer after the Options panel is laid out.
            deadline = time.monotonic() + 5
            world_map = option_control("Show world map", "check")
            while (not world_map or world_map.get("scrolled_away")) and time.monotonic() < deadline:
                time.sleep(0.05)
                world_map = option_control("Show world map", "check")
            check(world_map and not world_map.get("scrolled_away"),
                  f"the Sidebar jump follows the narrow layout ({world_map})")
            if world_map:
                result = writer.call("ui_act", {"id": world_map["id"], "action": "set_value",
                                                "value": int(not world_map.get("checked"))})
                changed = option_control("Show world map", "check")
                options_resize(1600)
                reflowed = option_control("Show world map", "check")
                check(not result.get("isError") and changed and reflowed and
                      changed.get("checked") != world_map.get("checked") and
                      reflowed.get("checked") == changed.get("checked"),
                      f"a change in an Options card survives reflow ({text_of(result)})")
            writer.call("command_run", {"command": "options_cancel"})
            writer.call("resize_window", {k: original[k] for k in ("width", "height")})
            writer.call("wait_until_idle", {"timeout_s": 60}, timeout=90)

            for command, label in (("options", "More information about collection management"),
                                   ("options_sidebar", "Show world map")):
                writer.call("command_run", {"command": command})
                options = writer.call("ui_state").get("structuredContent", {})
                panel = writer.call("ui_controls", {"scope": "panel", "contains": label}).get("structuredContent", {})
                check(options.get("view") == "options" and any(
                    label in c["label"] and not c.get("scrolled_away") for c in panel.get("controls", [])),
                    f"{command} lays out its settings on screen ({panel})")
                writer.call("command_run", {"command": "options_cancel"})
                check(writer.call("ui_state").get("structuredContent", {}).get("view") == "items",
                      "Cancel leaves Options and returns to Items")

            writer.call("select", {"names": ["beach.png"]})
            def sidebar_visible():
                return bool(writer.call("ui_controls", {"scope": "sidebar", "limit": 1})
                            .get("structuredContent", {}).get("controls"))

            before_sidebar = sidebar_visible()
            writer.call("ui_input", {"steps": "key shift+f4"})
            check(sidebar_visible() != before_sidebar, "Shift+F4 toggles the sidebar")
            writer.call("ui_input", {"steps": "key shift+f4"})
            check(sidebar_visible() == before_sidebar, "Shift+F4 restores the sidebar")
            for key, view in (("f4", "explore"), ("f8", "faces"), ("ctrl+f8", "batch"), ("f11", "media")):
                writer.call("ui_input", {"steps": f"key {key}"})
                reached = writer.call("ui_state").get("structuredContent", {}).get("view")
                check(reached == view, f"{key} opens {view} from Items (reached {reached})")
                writer.call("ui_input", {"steps": "key ctrl+f4"})
                after = writer.call("ui_state").get("structuredContent", {})
                check(after.get("view") == "items" and not after.get("full_screen"),
                      f"Ctrl+F4 returns from {view} to windowed Items")

            writer.call("select", {"names": ["beach.png", "walk.png"]})
            writer.call("wait_until_idle", {"timeout_s": 15})
            pair_paths = writer.call("ui_state").get("structuredContent", {}).get("selection", [])
            pin = writer.call("ui_act", {"id": "view/button/Pin B"})
            controls = writer.call("ui_controls", {"scope": "view", "contains": "Pin B"})
            check(not pin.get("isError") and any(c.get("checked")
                  for c in controls.get("structuredContent", {}).get("controls", [])), "Pin B pins the second file")
            if len(pair_paths) == 2:
                asked = writer.call("ui_act", {"id": "view/button/Delete B"})
                check(os.path.basename(pair_paths[1]) in text_of(asked), "Delete B asks about the second file")
                writer.call("dialog_respond", {"cancel": True})
                writer.call("ui_act", {"id": "view/button/Unselect B"})
                writer.call("wait_until_idle", {"timeout_s": 15})
                remaining = writer.call("ui_state").get("structuredContent", {}).get("selection", [])
                check(remaining == pair_paths[:1] and all(os.path.isfile(p) for p in pair_paths),
                      "Unselect B clears that pin and keeps the other file; cancelling Delete keeps both files")

            # Typed into the address box as a user types: pressed into, its text replaced, then Enter.
            writer.call("ui_act", {"id": "title/edit/address", "action": "type", "text": "beach"})
            writer.call("ui_act", {"id": "title/edit/address", "action": "key", "key": "enter"})
            writer.call("wait_until_idle", {"timeout_s": 60}, timeout=90)
            searched = writer.call("ui_state").get("structuredContent", {})
            used = writer.call("coverage").get("structuredContent", {}).get("controls", {})
            check(searched.get("search") == "beach" and searched.get("shown") == 1 and used.get("used", 0) >= 1,
                  f"ui_act types into the address box, Enter searches, and coverage counts the box used ({searched})")
            helped = writer.call("command_run", {"command": "view_help"})
            check(helped.get("isError") is True and "-mcp-allow:launch" in text_of(helped),
                  "opening a web page needs launch, which write does not include")
            writer.call("navigate", {"to": collection})
            writer.call("wait_until_idle", {"timeout_s": 60}, timeout=90)

            writer.call("select", {"names": ["large.png"]})
            writer.call("command_run", {"command": "view_fullscreen"})
            showing = writer.call("wait_until_idle", {"timeout_s": 0, "quiet_ms": 0}).get("structuredContent", {})
            check("loading media" not in showing.get("busy", []) or showing.get("idle") is False,
                  f"if the photo is still decoding, the window is not idle ({showing})")
            shown = writer.call("wait_until_idle", {"timeout_s": 90}, timeout=120).get("structuredContent", {})
            picture = writer.call("screenshot", {"settle_s": 0})
            images = [item for item in picture.get("content", []) if item.get("type") == "image"]
            data = base64.b64decode(images[0]["data"]) if images else b""
            check(shown.get("idle") is True and screenshot_has_photo_colour(data, bytes(large_colour)),
                  f"the large photo is rendered when the window settles "
                  f"({shown.get('busy')}, screenshot: {len(data)} bytes{', ' + text_of(picture) if not images else ''})")

            writer.call("command_run", {"command": "view_fullscreen"})

            # docs/product.md#another-screen, where there is one: the window and the other screen zoom the photo apart,
            # each framing what the other shows, and Close on that screen turns it off.
            def zooms():
                st = writer.call("ui_state").get("structuredContent", {})
                return st.get("zoom") or {}, st.get("other_screen")

            writer.call("command_run", {"command": "view_other_screen"})
            writer.call("wait_until_idle", {"timeout_s": 60}, timeout=90)
            window, other = zooms()
            if not other:
                print("  SKIP  another screen: there is one screen")
            else:
                check(not other.get("magnified") and not other.get("frames_window"),
                      f"another screen shows the photo fitted ({other})")
                writer.call("command_run", {"command": "view_zoom_100"})
                window, other = zooms()
                check(window.get("magnified") and not other.get("magnified") and other.get("frames_window"),
                      f"zooming the window leaves it fitted, framing what the window shows ({window}, {other})")
                writer.call("command_run", {"command": "view_zoom_fit"})
                writer.call("ui_input", {"steps": "point presentation 0.5 0.5\nwheel up 3"})
                window, other = zooms()
                check(other.get("magnified") and not window.get("magnified") and window.get("frames_other_screen"),
                      f"its wheel zooms it alone, and the window frames what it shows ({window}, {other})")
                writer.call("ui_input", {"steps": "point presentation 0.5 0.5\ndouble-click"})
                window, other = zooms()
                check(not other.get("magnified") and not window.get("frames_other_screen"),
                      f"a double-click there fits it again ({other})")
                at = other.get("close_at") or [0, 0]
                check(0.5 < at[0] < 1 and 0 < at[1] < 0.5, f"ui_state says where Close is, at its top right ({at})")
                closing = writer.call("ui_input",
                                      {"steps": f"point presentation 0.5 0.5\npoint presentation {at[0]} {at[1]}\nclick"})
                writer.call("wait_until_idle", {"timeout_s": 30}, timeout=60)
                left = zooms()[1]
                check(left is None, f"Close, at its top right, turns it off ({left}; {text_of(closing)[:100]})")

            writer.call("select", {"names": ["beach.png"]})
            writer.call("command_run", {"command": "tool_convert"})
            for fmt in ("PNG", "WEBP", "JPEG XL", "AVIF", "JPEG"):
                panel = writer.call("ui_controls", {"scope": "panel"})["structuredContent"]["controls"]
                radio = next(c for c in panel if c["kind"] == "radio" and c["label"].startswith(fmt + " -"))
                writer.call("ui_act", {"id": radio["id"], "action": "press"})
                panel = writer.call("ui_controls", {"scope": "panel"})["structuredContent"]["controls"]
                sliders = [i for i, c in enumerate(panel) if c["kind"] == "slider"]
                conflicts = [i for i, c in enumerate(panel) if c["kind"] == "radio"]
                lossless = [c for c in panel if c["label"] == "Lossless compression"]
                check(len(sliders) == int(fmt != "PNG") and all(i > max(conflicts) for i in sliders) and
                      len(lossless) == int(fmt in ("WEBP", "JPEG XL", "AVIF")),
                      f"only {fmt}'s encoding controls are shown, after conflict handling")
            writer.call("task_set", {"fields": {"Destination folder": outside}})
            writer.call("command_run", {"command": "tool_run"})
            writer.call("wait_until_idle", {"timeout_s": 60}, timeout=90)
            written = os.path.join(outside, "beach.jpg")
            info = writer.call("item_info", {"path": written}).get("structuredContent", {})
            size = (info.get("metadata", {}).get("width"), info.get("metadata", {}).get("height"))
            check(os.path.isfile(written) and size == (32, 24),
                  f"item_info reads a file Convert has just written, not the index's unread record of it ({info})")

            # A folder imported as Import would, without the window, takes nothing a second time.
            card = os.path.join(root, "card")
            os.makedirs(card)
            write_png(os.path.join(card, "IMG_1.png"), xmp=taken("2019-07-03T10:00:00"))
            asked = {"source": card, "destination": os.path.join(root, "imported"), "structure": "{created}"}
            first = writer.call("import_files", asked).get("structuredContent", {})
            check(first.get("imported") == 1 and
                  os.path.isfile(os.path.join(root, "imported", "2019-07-03", "IMG_1.png")),
                  f"import_files imports a folder into the folders its structure names ({first})")
            again = writer.call("import_files", asked)
            check(not again.get("isError") and again.get("structuredContent", {}).get("imported") == 0 and
                  "1 was imported before" in text_of(again),
                  f"and run again, imports nothing it took before, and says so ({text_of(again)})")

            # Outside files acquire dates and checksums while the first presence check is in flight.
            writer.call("command_run", {"command": "view_items"})
            shutil.copyfile(os.path.join(collection, "pompei.png"), os.path.join(card, "copy.png"))
            write_png(os.path.join(card, "new.png"), width=71, height=53, xmp=taken("2023-02-01T12:00:00"))
            writer.call("navigate", {"to": card})
            writer.call("wait_until_idle", {"timeout_s": 30})
            writer.call("command_run", {"command": "group_presence"})
            expected = {"Possible copy in collection", "Outside collection; no possible copy identified"}
            deadline = time.monotonic() + 15
            while True:
                snapshot = writer.call("snapshot", {"view": "items"})
                assert not snapshot.get("isError"), text_of(snapshot)
                nodes = snapshot["structuredContent"]["nodes"]
                names = {n["name"] for n in nodes}
                if expected <= names or time.monotonic() >= deadline:
                    break
                time.sleep(0.1)
            check(expected <= names, f"presence distinguishes the card's copy from a new photo ({names})")

            if sys.platform == "win32":
                windows_prompt(writer, collection, check)

            check(not writer.stray, f"nothing but the protocol on stdout ({writer.stray[:3]})")
        except (AssertionError, queue.Empty) as e:
            failures.append(str(e) or type(e).__name__)
            print(f"  FAIL  {e}")
        finally:
            try:
                code = writer.close()
                check(code == 0, f"the end of input ends the session that may write ({code})")
            except subprocess.TimeoutExpired:
                writer.process.kill()
                check(False, "the end of input ends the session that may write")

        language_stderr_path = language_session(exe, root, check, failures)
        faces_stderr_paths = faces_session(exe, root, check, failures)
        stderr_lifetime = window_lifetimes_session(exe, root, check) if sys.platform == "win32" else None

        if failures:
            logs = [("session", stderr_path), ("session that may write", writer_stderr_path)]
            if language_stderr_path:
                logs.append(("French session", language_stderr_path))
            if stderr_lifetime:
                logs.append(("window lifetime session", stderr_lifetime))
            logs += [(f"faces session {i + 1}", path) for i, path in enumerate(faces_stderr_paths)]
            for name, path in logs:
                if not os.path.isfile(path):
                    continue
                with open(path, encoding="utf-8", errors="replace") as f:
                    print(f"\n  The {name}'s stderr, last lines:")
                    for line in f.read().splitlines()[-30:]:
                        print(f"    {line}")

    print(f"Agent session: {checks} checks, {len(failures)} failed")
    return 1 if failures else 0


if __name__ == "__main__":
    if len(sys.argv) not in (2, 3):
        sys.exit("usage: test_mcp_session.py <path to diffractor> [libdesktop tools directory]")
    sys.path.insert(0, sys.argv[2] if len(sys.argv) == 3 else
                    os.path.join(os.path.dirname(__file__), "..", "..", "libdesktop", "tools"))
    sys.exit(main(sys.argv[1]))
