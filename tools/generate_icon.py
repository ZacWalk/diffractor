"""Diffractor's four interlocking squares, translated from the square canvas in logo.html, and the pictures its
installer shows."""

import math
import struct
import sys
from pathlib import Path
from typing import Sequence

sys.dont_write_bytecode = True
from iconlib import Canvas, Colour, Paint, generate

ROOT = Path(__file__).resolve().parents[1]
HEADER_PATH = ROOT / "installer/installer-header.bmp"
WELCOME_PATH = ROOT / "installer/installer-welcome.bmp"

GREEN: Colour = (0x00, 0xFF, 0x88)
BLUE: Colour = (0x00, 0x88, 0xFF)
RED: Colour = (0xFF, 0x00, 0x20)
YELLOW: Colour = (0xFF, 0xDD, 0x00)


def draw(canvas: Canvas) -> None:
    """Use logo.html's geometry, clipping and radial gradients with a saturated palette."""
    def square(x: int, y: int, colour: Colour, clips: tuple[tuple[int, int, int, int], ...]) -> None:
        dark = tuple(channel - math.floor(channel * 0.33 + 0.5) for channel in colour)
        border = tuple(channel // 2 for channel in colour)

        def gradient(px: float, py: float) -> Colour:
            dx, dy = px * 9 - (x + 160), py * 9 - (y + 160)
            a, b, c = -80900, -80 * (dx + dy) - 5800, dx * dx + dy * dy - 100
            t = max(0.0, min(1.0, (-b - math.sqrt(max(0.0, b * b - 4 * a * c))) / (2 * a)))
            return tuple(math.floor(start + (end - start) * t + 0.5)
                         for start, end in zip(colour, dark))

        def clipped_rect(left: int, top: int, right: int, bottom: int, paint: Paint) -> None:
            for cx, cy, cr, cb in clips:
                l, t, r, b = max(left, cx), max(top, cy), min(right, cr), min(bottom, cb)
                canvas.rect(l / 9, t / 9, (r - l) / 9, (b - t) / 9, paint)

        clipped_rect(x - 10, y - 10, x + 410, y + 410, border)
        clipped_rect(x + 10, y + 10, x + 390, y + 390, gradient)

    whole = ((0, 0, 900, 900),)
    square(250, 10, GREEN, whole)
    square(490, 250, BLUE, whole)
    square(250, 490, RED, whole)
    square(10, 250, YELLOW, ((0, 0, 240, 900), (240, 420, 900, 910)))


# The welcome and finish pages' panel is drawn in libdesktop's dark look: its ground, text and selection blue, and
# the comparison table's gold for the better of two values and grey for a fact both files share.
GROUND_TOP: Colour = (54, 56, 61)
GROUND_BOTTOM: Colour = (21, 22, 25)
GLOW: Colour = (255, 250, 230)
TEXT: Colour = (238, 238, 238)
SELECTED: Colour = (2, 136, 209)
RANK: Colour = (196, 178, 128)
SAME: Colour = (154, 154, 154)


def _mix(a: Sequence[float], b: Sequence[float], t: float) -> list[float]:
    return [x + (y - x) * t for x, y in zip(a, b)]


def _logo(size: int) -> bytes:
    canvas = Canvas(size)
    draw(canvas)
    return canvas.rgba()


def _over(ground: list[float], rgba: bytes, offset: int) -> list[float]:
    return _mix(ground, rgba[offset:offset + 3], rgba[offset + 3] / 255.0)


def _bmp24(width: int, height: int, rgb: bytes) -> bytes:
    """An uncompressed 24-bit bitmap, stored bottom up, as NSIS's pages show one."""
    stride = (width * 3 + 3) & ~3
    pixels = bytearray()
    for y in reversed(range(height)):
        row = rgb[y * width * 3:(y + 1) * width * 3]
        bgr = bytearray(row)
        bgr[0::3], bgr[2::3] = row[2::3], row[0::3]
        pixels += bgr + bytes(stride - width * 3)
    header = struct.pack("<IiiHHIIiiII", 40, width, height, 1, 24, 0, len(pixels), 2835, 2835, 0, 0)
    return struct.pack("<2sIHHI", b"BM", 54 + len(pixels), 0, 0, 54) + header + bytes(pixels)


def installer_header() -> bytes:
    """The header of the installer's inner pages: the logo at its right, on the pages' white."""
    width, height, side = 150, 57, 48
    logo = _logo(side)
    left, top = width - side - 6, (height - side) // 2
    rgb = bytearray()
    for y in range(height):
        for x in range(width):
            pixel = [255.0, 255.0, 255.0]
            if left <= x < left + side and top <= y < top + side:
                pixel = _over(pixel, logo, ((y - top) * side + x - left) * 4)
            rgb += bytes(round(c) for c in pixel)
    return _bmp24(width, height, bytes(rgb))


def _view(u: float, v: float, aspect: float, sunset: bool) -> list[float]:
    """The scene both panes show, at (u, v) across and down it: the sun over two ridges, by day in the logo's blue
    and green, and at sunset in its yellow and red. Distances are in widths, so the sun stays round."""
    if sunset:
        sky = _mix((30, 32, 84), _mix(YELLOW, RED, 0.45), min(1.0, v / 0.6) ** 1.5)
        sun_u, sun_v, radius, sun, halo = 0.38, 0.56, 0.14, (255, 236, 160), 0.55
        far, near = (100, 36, 62), (32, 18, 30)
    else:
        sky = _mix(_mix(BLUE, (0, 0, 0), 0.25), _mix(BLUE, (255, 255, 255), 0.75), min(1.0, v / 0.6))
        sun_u, sun_v, radius, sun, halo = 0.72, 0.24, 0.09, (255, 250, 220), 0.25
        far, near = _mix(GREEN, (160, 200, 210), 0.45), _mix(GREEN, (0, 0, 0), 0.55)
    if v < 0.57 + 0.06 * math.sin(u * 5.0 + 0.9):
        distance = math.hypot(u - sun_u, (v - sun_v) * aspect)
        if distance < radius:
            return list(sun)
        return _mix(sky, sun, halo * math.exp(-(distance - radius) / 0.12))
    if v < 0.76 + 0.05 * math.sin(u * 8.5 + 2.3):
        return list(far)
    return _mix(near, (0, 0, 0), (v - 0.76) * 0.8)


def _letter(name: str) -> bytes:
    """A or B, as the compare view names its two panes, stroked on a 14-pixel square with the letter centred."""
    canvas = Canvas(14, 14.0)

    def bowl(x: float, top: float, bottom: float) -> list[tuple[float, float]]:
        r = (bottom - top) / 2
        arc = [(x + r * math.cos(a), top + r + r * math.sin(a))
               for a in (math.pi * (k / 12 - 0.5) for k in range(13))]
        return [(3.2, top), *arc, (3.2, bottom)]

    if name == "A":
        canvas.line(((2.2, 13.0), (7.0, 1.0), (11.8, 13.0)), 1.8, TEXT)
        canvas.line(((4.2, 9.0), (9.8, 9.0)), 1.8, TEXT)
    else:
        canvas.line(((3.2, 1.0), (3.2, 13.0)), 1.8, TEXT)
        canvas.line(bowl(7.2, 1.0, 6.8), 1.8, TEXT)
        canvas.line(bowl(7.6, 6.8, 13.0), 1.8, TEXT)
    return canvas.rgba()


def installer_welcome() -> bytes:
    """The welcome and finish pages' panel: one scene by day and at sunset, side by side as Diffractor compares two
    files - its panes named A and B, the active one underlined, a divider between them and rows of the comparison
    table under them - above the logo lit from behind."""
    width, height = 164, 314
    margin, pane, divider = 12, 65, 2
    lefts = (margin, width - margin - pane)
    letter_top, pane_top, pane_height = 10, 32, 78
    # Each row's A and B values: their lengths, and which is ranked the better; a B of 0 is "=", the same as A.
    rows = ((30, 24, 0), (34, 34, 1), (26, 0, None))
    rows_top, row_pitch = pane_top + pane_height + 10, 8
    canvas = [[_mix(GROUND_TOP, GROUND_BOTTOM, y / (height - 1)) for _ in range(width)] for y in range(height)]

    def fill(left: int, top: int, w: int, h: int, colour: Sequence[float], alpha: float = 1.0) -> None:
        for y in range(top, top + h):
            for x in range(left, left + w):
                canvas[y][x] = _mix(canvas[y][x], colour, alpha)

    for i, left in enumerate(lefts):
        for py in range(pane_height):
            for px in range(pane):
                samples = [_view((px + (sx + 0.5) / 4) / pane, (py + (sy + 0.5) / 4) / pane_height,
                                 pane_height / pane, i == 1) for sy in range(4) for sx in range(4)]
                canvas[pane_top + py][left + px] = [sum(c) / len(samples) for c in zip(*samples)]
        # A, the active pane, is lit and underlined; B is dimmed, as the compare view draws them.
        letter, letter_left, strength = _letter("AB"[i]), left + (pane - 14) // 2, 1.0 if i == 0 else 0.5
        for gy in range(14):
            for gx in range(14):
                fill(letter_left + gx, letter_top + gy, 1, 1, TEXT, letter[(gy * 14 + gx) * 4 + 3] / 255.0 * strength)
        if i == 0:
            fill(letter_left + 1, letter_top + 17, 12, 2, SELECTED)
        for r, row in enumerate(rows):
            top, length = rows_top + r * row_pitch, row[i]
            if length:
                fill(left + 2, top, length, 3, RANK if row[2] == i else TEXT, 0.85 if row[2] == i else 0.45)
            else:
                fill(left + 2, top, 6, 1, SAME, 0.9)
                fill(left + 2, top + 2, 6, 1, SAME, 0.9)
    fill((width - divider) // 2, letter_top, divider, pane_top + pane_height - letter_top, (110, 113, 120), 0.6)

    side = 128
    logo = _logo(side)
    logo_left, logo_top = (width - side) // 2, height - side - 28
    glow_x, glow_y = logo_left + side / 2, logo_top + side / 2
    rgb = bytearray()
    for y in range(height):
        for x in range(width):
            glow = max(0.0, 1.0 - math.hypot(x - glow_x, y - glow_y) / 112.0)
            pixel = _mix(canvas[y][x], GLOW, 0.5 * glow * glow)
            if logo_left <= x < logo_left + side and logo_top <= y < logo_top + side:
                pixel = _over(pixel, logo, ((y - logo_top) * side + x - logo_left) * 4)
            rgb += bytes(min(255, max(0, round(c))) for c in pixel)
    return _bmp24(width, height, bytes(rgb))


def _sync(path: Path, expected: bytes, check: bool) -> int:
    current = path.read_bytes() if path.exists() else None
    if current == expected:
        return 0
    if check:
        print(f"STALE: {path}")
        return 1
    path.write_bytes(expected)
    return 0


if __name__ == "__main__":
    status = generate(draw, ROOT / "src/Res/app.ico", {
        ROOT / "installer/Diffractor.ico": 256,
        ROOT / "src/Res/app.png": 512,
        ROOT / "src/Res/app-icon.bmp": 128,
        ROOT / "src/Res/app-icon.icns": 512,
        ROOT / "src/Res/logo.png": 60,
        ROOT / "src/Res/logo30.png": 30,
        ROOT / "src/Res/logo15.png": 15,
        # The Linux package's icon theme sizes beside src/Res/app.png, which is its 512.
        **{ROOT / f"packaging/linux/icons/hicolor/{size}x{size}/apps/com.diffractor.Diffractor.png": size
           for size in (64, 128, 256)},
    })
    # The installer's pictures come with the default resources, never in place of one --output asks for.
    arguments = sys.argv[1:]
    if not any(a == "--output" or a.startswith("--output=") for a in arguments):
        check = "--check" in arguments
        status |= _sync(HEADER_PATH, installer_header(), check)
        status |= _sync(WELCOME_PATH, installer_welcome(), check)
    raise SystemExit(status)
