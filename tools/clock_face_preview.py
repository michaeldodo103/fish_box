#!/usr/bin/env python3
"""M3.14 clock face offline preview (mirrors components/tank_scene/clock_face.c).

Renders the five watch styles at 360x360 for visual tuning before
porting parameters to C. Output goes to art_src/preview/ (not tracked).

Usage:
    py -3 tools/clock_face_preview.py                 # 5 faces + sheet at 10:09:36
    py -3 tools/clock_face_preview.py --hh 20 --mm 18 --ss 34
"""
import math
import os
import sys

from PIL import Image

W = H = 360
CX = CY = 180.0
PI = math.pi
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT_DIR = os.path.join(ROOT, "art_src", "preview")

# 5x7 digits (bit4 = left) for date window
DIGITS = {
    "0": (0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E),
    "1": (0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E),
    "2": (0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F),
    "3": (0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E),
    "4": (0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02),
    "5": (0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E),
    "6": (0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E),
    "7": (0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08),
    "8": (0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E),
    "9": (0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C),
    "-": (0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00),
}

STYLES = ["emerald_diver", "panda_chrono", "octagon_sport", "oak_digital", "mrg_gassan"]
NAMES = ["翡翠潜水", "熊猫计时", "八角运动", "橡树数显", "MR-G 月山"]

# 5x7 font (bit4 = left column) for bezel / brand lettering
FONT5 = {
    "0": DIGITS["0"], "1": DIGITS["1"], "2": DIGITS["2"], "3": DIGITS["3"], "4": DIGITS["4"],
    "5": DIGITS["5"], "6": DIGITS["6"], "7": DIGITS["7"], "8": DIGITS["8"], "9": DIGITS["9"],
    "-": DIGITS["-"],
    "A": (0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11),
    "B": (0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E),
    "C": (0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E),
    "D": (0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E),
    "E": (0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F),
    "F": (0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10),
    "G": (0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0E),
    "H": (0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11),
    "I": (0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E),
    "J": (0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C),
    "K": (0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11),
    "L": (0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F),
    "M": (0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11),
    "N": (0x11, 0x11, 0x19, 0x15, 0x13, 0x11, 0x11),
    "O": (0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E),
    "P": (0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10),
    "Q": (0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D),
    "R": (0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11),
    "S": (0x0E, 0x11, 0x10, 0x0E, 0x01, 0x11, 0x0E),
    "T": (0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04),
    "U": (0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E),
    "V": (0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04),
    "W": (0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11),
    "X": (0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11),
    "Y": (0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04),
    "Z": (0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F),
    ".": (0x00, 0x00, 0x00, 0x00, 0x00, 0x06, 0x06),
    " ": (0x00,) * 7,
}

# 3x5 small font (bit2 = left) for rehaut labels / subdial lettering
FONT3 = {
    "A": (2, 5, 7, 5, 5), "B": (6, 5, 6, 5, 6), "C": (3, 4, 4, 4, 3), "D": (6, 5, 5, 5, 6),
    "E": (7, 4, 6, 4, 7), "F": (7, 4, 6, 4, 4), "G": (3, 4, 5, 5, 3), "H": (5, 5, 7, 5, 5),
    "I": (7, 2, 2, 2, 7), "J": (1, 1, 1, 5, 2), "K": (5, 5, 6, 5, 5), "L": (4, 4, 4, 4, 7),
    "M": (5, 7, 7, 5, 5), "N": (5, 7, 5, 5, 5), "O": (2, 5, 5, 5, 2), "P": (6, 5, 6, 4, 4),
    "Q": (2, 5, 5, 6, 3), "R": (6, 5, 6, 5, 5), "S": (3, 4, 2, 1, 6), "T": (7, 2, 2, 2, 2),
    "U": (5, 5, 5, 5, 7), "V": (5, 5, 5, 5, 2), "W": (5, 5, 7, 7, 5), "X": (5, 5, 2, 5, 5),
    "Y": (5, 5, 2, 2, 2), "Z": (7, 1, 2, 4, 7),
    "0": (7, 5, 5, 5, 7), "1": (2, 6, 2, 2, 7), "2": (6, 1, 2, 4, 7), "3": (6, 1, 2, 1, 6),
    "4": (5, 5, 7, 1, 1), "5": (7, 4, 6, 1, 6), "6": (3, 4, 7, 5, 7), "7": (7, 1, 2, 2, 2),
    "8": (7, 5, 7, 5, 7), "9": (7, 5, 7, 1, 6),
    ".": (0, 0, 0, 0, 2), "-": (0, 0, 7, 0, 0), " ": (0, 0, 0, 0, 0),
}


def clamp(v, lo, hi):
    return lo if v < lo else (hi if v > hi else v)


def mix(a, b, t):
    t = clamp(t, 0.0, 1.0)
    return (a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t)


def scalec(c, k):
    return (clamp(c[0] * k, 0, 255), clamp(c[1] * k, 0, 255), clamp(c[2] * k, 0, 255))


def addc(c, dr, dg, db):
    return (clamp(c[0] + dr, 0, 255), clamp(c[1] + dg, 0, 255), clamp(c[2] + db, 0, 255))


def polar(ang_deg, r):
    a = math.radians(ang_deg)
    return (CX + math.sin(a) * r, CY - math.cos(a) * r)


class Canvas:
    def __init__(self):
        # stand-in for the dimmed aquarium background (12 px ring shows at the rim)
        self.im = Image.new("RGB", (W, H), (0, 0, 0))
        self.px = self.im.load()
        for y in range(H):
            for x in range(W):
                d = math.hypot(x + 0.5 - CX, y + 0.5 - CY)
                t = clamp(y / 360.0, 0.0, 1.0)
                c = mix((14, 48, 56), (5, 20, 34), t)
                if d > 178:
                    c = (0, 0, 0)
                self.px[x, y] = (int(c[0]), int(c[1]), int(c[2]))

    def put(self, x, y, col, a=1.0):
        if a <= 0.0 or x < 0 or x >= W or y < 0 or y >= H:
            return
        if a >= 1.0:
            self.px[x, y] = (int(clamp(col[0], 0, 255)), int(clamp(col[1], 0, 255)), int(clamp(col[2], 0, 255)))
            return
        r, g, b = self.px[x, y]
        self.px[x, y] = (
            int(clamp(r + (col[0] - r) * a + 0.5, 0, 255)),
            int(clamp(g + (col[1] - g) * a + 0.5, 0, 255)),
            int(clamp(b + (col[2] - b) * a + 0.5, 0, 255)),
        )

    def disc(self, cx, cy, r, colfn, a=1.0):
        """Fill circle r (SDF AA). colfn(dx,dy,d) -> rgb or fixed rgb."""
        x0 = max(0, int(math.floor(cx - r - 1)))
        x1 = min(W - 1, int(math.ceil(cx + r + 1)))
        y0 = max(0, int(math.floor(cy - r - 1)))
        y1 = min(H - 1, int(math.ceil(cy + r + 1)))
        fn = colfn if callable(colfn) else (lambda dx, dy, d: colfn)
        for y in range(y0, y1 + 1):
            dy = y + 0.5 - cy
            for x in range(x0, x1 + 1):
                dx = x + 0.5 - cx
                d = math.hypot(dx, dy)
                cov = clamp(r - d + 0.5, 0.0, 1.0)
                if cov <= 0.0:
                    continue
                self.put(x, y, fn(dx, dy, d), a * cov)

    def ring(self, cx, cy, r0, r1, colfn, a=1.0):
        x0 = max(0, int(math.floor(cx - r1 - 1)))
        x1 = min(W - 1, int(math.ceil(cx + r1 + 1)))
        y0 = max(0, int(math.floor(cy - r1 - 1)))
        y1 = min(H - 1, int(math.ceil(cy + r1 + 1)))
        fn = colfn if callable(colfn) else (lambda dx, dy, d: colfn)
        for y in range(y0, y1 + 1):
            dy = y + 0.5 - cy
            for x in range(x0, x1 + 1):
                dx = x + 0.5 - cx
                d = math.hypot(dx, dy)
                cov = clamp(min(d - r0, r1 - d) + 0.5, 0.0, 1.0)
                if cov <= 0.0:
                    continue
                self.put(x, y, fn(dx, dy, d), a * cov)

    def capsule(self, x0, y0, x1, y1, w0, w1, col, a=1.0):
        """Tapered capsule (w0/w1 are half-widths at the endpoints)."""
        ex, ey = x1 - x0, y1 - y0
        l2 = ex * ex + ey * ey
        wm = max(w0, w1) + 1.5
        bx0 = max(0, int(math.floor(min(x0, x1) - wm)))
        bx1 = min(W - 1, int(math.ceil(max(x0, x1) + wm)))
        by0 = max(0, int(math.floor(min(y0, y1) - wm)))
        by1 = min(H - 1, int(math.ceil(max(y0, y1) + wm)))
        inv = 1.0 / l2 if l2 > 1e-9 else 0.0
        for y in range(by0, by1 + 1):
            py = y + 0.5 - y0
            for x in range(bx0, bx1 + 1):
                px = x + 0.5 - x0
                t = clamp((px * ex + py * ey) * inv, 0.0, 1.0)
                qx = px - ex * t
                qy = py - ey * t
                d = math.hypot(qx, qy)
                r = w0 + (w1 - w0) * t
                cov = clamp(r - d + 0.5, 0.0, 1.0)
                if cov <= 0.0:
                    continue
                self.put(x, y, col, a * cov)

    def poly(self, pts, col, a=1.0):
        """Convex polygon (SDF over edge half-planes; AA edges)."""
        n = len(pts)
        cx = sum(p[0] for p in pts) / n
        cy = sum(p[1] for p in pts) / n
        edges = []
        for i in range(n):
            ax, ay = pts[i]
            bx, by = pts[(i + 1) % n]
            ex, ey = bx - ax, by - ay
            l = math.hypot(ex, ey)
            if l < 1e-6:
                continue
            nx, ny = ey / l, -ex / l
            # normal pointing away from centroid
            if (ax - cx) * nx + (ay - cy) * ny < 0:
                nx, ny = -nx, -ny
            edges.append((ax, ay, nx, ny))
        bx0 = max(0, int(math.floor(min(p[0] for p in pts) - 1)))
        bx1 = min(W - 1, int(math.ceil(max(p[0] for p in pts) + 1)))
        by0 = max(0, int(math.floor(min(p[1] for p in pts) - 1)))
        by1 = min(H - 1, int(math.ceil(max(p[1] for p in pts) + 1)))
        for y in range(by0, by1 + 1):
            py = y + 0.5
            for x in range(bx0, bx1 + 1):
                px = x + 0.5
                sd = -1e9
                for ax, ay, nx, ny in edges:
                    d = (px - ax) * nx + (py - ay) * ny
                    if d > sd:
                        sd = d
                cov = clamp(0.5 - sd, 0.0, 1.0)
                if cov <= 0.0:
                    continue
                self.put(x, y, col, a * cov)

    def rrect(self, cx, cy, hs, cr, colfn, a=1.0, inside=True):
        """Rounded square region (SDF AA). colfn(dx,dy,sdf) or rgb."""
        x0 = max(0, int(math.floor(cx - hs - 1)))
        x1 = min(W - 1, int(math.ceil(cx + hs + 1)))
        y0 = max(0, int(math.floor(cy - hs - 1)))
        y1 = min(H - 1, int(math.ceil(cy + hs + 1)))
        fn = colfn if callable(colfn) else (lambda dx, dy, s: colfn)
        for y in range(y0, y1 + 1):
            dy = y + 0.5 - cy
            for x in range(x0, x1 + 1):
                dx = x + 0.5 - cx
                s = rrect_sdf(dx, dy, hs, cr)
                cov = clamp(0.5 - s, 0.0, 1.0) if inside else clamp(0.5 + s, 0.0, 1.0)
                if cov <= 0.0:
                    continue
                self.put(x, y, fn(dx, dy, s), a * cov)

    def text(self, cx, cy, s, scale, col, a=1.0):
        cw = 5 * scale
        gap = scale
        tw = len(s) * cw + (len(s) - 1) * gap
        x0 = int(round(cx - tw / 2.0))
        y0 = int(round(cy - 7 * scale / 2.0))
        for i, ch in enumerate(s):
            rows = DIGITS.get(ch)
            if not rows:
                continue
            for ry, bits in enumerate(rows):
                for cxi in range(5):
                    if bits & (1 << (4 - cxi)):
                        px0 = x0 + i * (cw + gap) + cxi * scale
                        py0 = y0 + ry * scale
                        for yy in range(scale):
                            for xx in range(scale):
                                self.put(px0 + xx, py0 + yy, col, a)


def rrect_sdf(dx, dy, hs, cr):
    qx = abs(dx) - (hs - cr)
    qy = abs(dy) - (hs - cr)
    ox = qx if qx > 0 else 0.0
    oy = qy if qy > 0 else 0.0
    return math.hypot(ox, oy) + min(max(qx, qy), 0.0) - cr


def octagon_sdf(dx, dy, R):
    """Regular octagon, circumradius R, flat top/bottom/left/right edges."""
    ap = R * math.cos(math.radians(22.5))
    sd = -1e9
    for k in range(8):
        ang = math.radians(k * 45.0)
        d = dx * math.cos(ang) + dy * math.sin(ang) - ap
        if d > sd:
            sd = d
    return sd


def arc_bar(cv, ang, r0, r1, hw, col, a=1.0):
    x0, y0 = polar(ang, r0)
    x1, y1 = polar(ang, r1)
    cv.capsule(x0, y0, x1, y1, hw, hw, col, a)


def rect_marker(cv, ang, r0, r1, hw0, hw1, steel, lume, lume_in=1.5, steel_hw=None):
    x0, y0 = polar(ang, r0)
    x1, y1 = polar(ang, r1)
    cv.capsule(x0, y0, x1, y1, hw0, hw1, steel, 1.0)
    if lume is not None:
        xa, ya = polar(ang, r0 + lume_in)
        xb, yb = polar(ang, r1 - lume_in)
        cv.capsule(xa, ya, xb, yb, hw0 * 0.55, hw1 * 0.55, lume, 1.0)


def bar_marker(cv, ang, r0, r1, off, hw, steel, lume):
    """Hour marker built from (one or two) bars offset perpendicular to the radial line."""
    cx0, cy0 = polar(ang, r0)
    cx1, cy1 = polar(ang, r1)
    a = math.radians(ang)
    # perpendicular unit vector
    px, py = math.cos(a), math.sin(a)
    for sgn in ((-1.0, 1.0) if off > 0 else (0.0,)):
        dx, dy = px * off * sgn, py * off * sgn
        cv.capsule(cx0 + dx, cy0 + dy, cx1 + dx, cy1 + dy, hw, hw, steel, 1.0)
        if lume is not None:
            cv.capsule(cx0 + dx, cy0 + dy, cx1 + dx, cy1 + dy, hw * 0.55, hw * 0.55, lume, 1.0)


def date_window(cv, cx, cy, day, valid, frame_col, bg_col, digit_col):
    # frame + inner panel + 2 digits (5x7 scaled 2 -> 10x14)
    for y in range(int(cy - 13), int(cy + 14)):
        for x in range(int(cx - 16), int(cx + 17)):
            dx = x + 0.5 - cx
            dy = y + 0.5 - cy
            s_out = rrect_sdf(dx, dy, 14.0, 3.5)
            s_in = rrect_sdf(dx, dy, 12.2, 2.5)
            cov_out = clamp(0.5 - s_out, 0, 1)
            if cov_out <= 0:
                continue
            if s_in < -0.3:
                cv.put(x, y, bg_col, cov_out)
            else:
                cv.put(x, y, frame_col, cov_out)
    txt = f"{day:02d}" if valid else "--"
    cv.text(cx, cy, txt, 2, digit_col)


def text5(cv, cx, cy, s, sc, col, gap=None, shadow=None):
    """Centered 5x7 text; gap in px. Optional drop shadow (offset +1,+1)."""
    gap = sc if gap is None else gap
    n = len(s)
    cw = 5 * sc
    tw = n * cw + (n - 1) * gap
    x0 = cx - tw / 2.0
    y0 = cy - 7 * sc / 2.0
    passes = ([(shadow, 1, 1)] if shadow else []) + [(col, 0, 0)]
    for pcol, ox, oy in passes:
        for i, ch in enumerate(s):
            rows = FONT5.get(ch)
            if not rows:
                continue
            for ry, bits in enumerate(rows):
                for cxi in range(5):
                    if bits & (1 << (4 - cxi)):
                        px0 = int(round(x0 + i * (cw + gap) + cxi * sc)) + ox
                        py0 = int(round(y0 + ry * sc)) + oy
                        for yy in range(sc):
                            for xx in range(sc):
                                cv.put(px0 + xx, py0 + yy, pcol, 1.0)


def text3(cv, cx, cy, s, sc, col, gap=None, shadow=None):
    """Centered 3x5 text; gap in px."""
    gap = sc if gap is None else gap
    n = len(s)
    cw = 3 * sc
    tw = n * cw + (n - 1) * gap
    x0 = cx - tw / 2.0
    y0 = cy - 5 * sc / 2.0
    passes = ([(shadow, 1, 1)] if shadow else []) + [(col, 0, 0)]
    for pcol, ox, oy in passes:
        for i, ch in enumerate(s):
            rows = FONT3.get(ch)
            if not rows:
                continue
            for ry, bits in enumerate(rows):
                for cxi in range(3):
                    if bits & (1 << (2 - cxi)):
                        px0 = int(round(x0 + i * (cw + gap) + cxi * sc)) + ox
                        py0 = int(round(y0 + ry * sc)) + oy
                        for yy in range(sc):
                            for xx in range(sc):
                                cv.put(px0 + xx, py0 + yy, pcol, 1.0)


def arc_text(cv, s, ang_c, r, sc, col, font, gap_px=2, shadow=None, ocx=CX, ocy=CY):
    """Text along a circle around (ocx, ocy): chars spaced evenly around ang_c (0=12 o'clock).
    Per-pixel inverse mapping with 2x2 supersampling for clean AA."""
    n = len(s)
    w = 3 if font is FONT3 else 5
    h = 5 if font is FONT3 else 7
    step = (w * sc + gap_px) / r * 57.29578
    for i, ch in enumerate(s):
        rows = font.get(ch)
        if ch == " " or not rows:
            continue
        ang = ang_c + (i - (n - 1) / 2.0) * step
        a = math.radians(ang)
        cx = ocx + math.sin(a) * r
        cy = ocy - math.cos(a) * r
        ca, sa = math.cos(a), math.sin(a)
        ext = (w * sc + h * sc) / 2.0 + 1.5
        passes = ([(shadow, 1.0, 1.0)] if shadow else []) + [(col, 0.0, 0.0)]
        x0 = int(math.floor(cx - ext))
        x1 = int(math.ceil(cx + ext))
        y0 = int(math.floor(cy - ext))
        y1 = int(math.ceil(cy + ext))
        for pcol, ox, oy in passes:
            for py in range(y0, y1 + 1):
                for px in range(x0, x1 + 1):
                    cov = 0.0
                    for sy in (0.25, 0.75):
                        for sx in (0.25, 0.75):
                            fx = px + sx - ox - cx
                            fy = py + sy - oy - cy
                            lx = fx * ca + fy * sa + w * sc / 2.0
                            ly = -fx * sa + fy * ca + h * sc / 2.0
                            if 0.0 <= lx < w * sc and 0.0 <= ly < h * sc:
                                cxi = int(lx / sc)
                                ry = int(ly / sc)
                                if rows[ry] & (1 << (w - 1 - cxi)):
                                    cov += 0.25
                    if cov > 0.0:
                        cv.put(px, py, pcol, cov)


# ---------------- static face bakes ----------------

def rrect_wh_sdf(dx, dy, hx, hy, cr):
    qx = abs(dx) - (hx - cr)
    qy = abs(dy) - (hy - cr)
    ox = qx if qx > 0 else 0.0
    oy = qy if qy > 0 else 0.0
    return math.hypot(ox, oy) + min(max(qx, qy), 0.0) - cr


def bake_emerald(cv, day, valid):
    inner, outer = (11, 74, 60), (7, 46, 38)
    cv.ring(CX, CY, 140.0, 168.0, lambda dx, dy, d: mix(inner, outer, (d - 140.0) / 28.0))
    # outer rim highlight
    cv.ring(CX, CY, 166.2, 168.0, lambda dx, dy, d: (30, 96, 80), 0.7)
    # minute ticks
    for k in range(1, 60):
        ang = k * 6.0
        if k % 5 == 0:
            arc_bar(cv, ang, 146.0, 162.5, 1.5, (224, 234, 228), 0.95)
        else:
            arc_bar(cv, ang, 150.0, 162.0, 0.75, (175, 198, 188), 0.65)
    # 12 o'clock pearl
    pearl = polar(0.0, 153.5)
    cv.disc(pearl[0], pearl[1], 6.8, (24, 92, 74), 0.9)
    cv.disc(pearl[0], pearl[1], 5.0, lambda dx, dy, d: mix((236, 248, 238), (196, 226, 208), d / 5.0))
    # dial sunray
    c0, c1 = (28, 122, 92), (11, 60, 46)

    def dial(dx, dy, d):
        ang = math.atan2(dy, dx)
        t = d / 140.0
        c = mix(c0, c1, t)
        k = 1.0 + 0.055 * math.sin(ang * 72.0) + 0.022 * math.sin(ang * 5.0 + 1.3)
        return scalec(c, k)

    cv.disc(CX, CY, 140.0, dial)
    # dark separation line between bezel and dial
    cv.ring(CX, CY, 140.0, 141.6, (5, 26, 21), 0.9)
    # hour markers
    steel, lume = (200, 212, 208), (207, 233, 214)
    for h in range(1, 12):
        if h == 3:
            continue
        ang = h * 30.0
        rect_marker(cv, ang, 108.0, 126.0, 4.5, 4.5, steel, lume, 1.5)
    # 12 o'clock inverted triangle
    tp = [polar(0.0, 110.0), polar(-5.6, 132.0), polar(5.6, 132.0)]
    cv.poly(tp, steel, 1.0)
    tl = [polar(0.0, 115.0), polar(-3.4, 129.0), polar(3.4, 129.0)]
    cv.poly(tl, lume, 1.0)
    # date window
    date_window(cv, 272.0, 180.0, day, valid, (150, 160, 158), (242, 244, 241), (18, 22, 20))


def bake_panda(cv, day, valid):
    del day, valid  # no date on the chrono
    cv.ring(CX, CY, 140.0, 168.0, lambda dx, dy, d: mix((22, 24, 27), (13, 14, 16), (d - 140.0) / 28.0))
    cv.ring(CX, CY, 166.4, 168.0, (54, 58, 62), 0.7)
    # tachymeter ticks
    for k in range(1, 60):
        ang = k * 6.0
        if k % 5 == 0:
            arc_bar(cv, ang, 145.0, 162.0, 1.25, (228, 228, 222), 0.95)
        else:
            arc_bar(cv, ang, 150.0, 162.0, 0.65, (170, 170, 168), 0.65)
    # 12 o'clock triangle
    cv.poly([polar(0.0, 147.0), polar(-4.5, 163.0), polar(4.5, 163.0)], (228, 228, 222), 0.95)
    # inner silver line
    cv.ring(CX, CY, 139.0, 141.2, (186, 189, 187), 1.0)
    # ivory dial with subtle concentric texture
    def dial(dx, dy, d):
        c = mix((241, 239, 232), (217, 215, 207), d / 140.0)
        return scalec(c, 1.0 + 0.010 * math.sin(d * 2.4))

    cv.disc(CX, CY, 140.0, dial)
    # three black subdials
    subs = [(114.0, 180.0), (180.0, 246.0), (246.0, 180.0)]
    for sx, sy in subs:
        cv.disc(sx, sy, 31.0, lambda dx, dy, d, sx=sx, sy=sy: mix((30, 33, 36), (17, 19, 21), d / 31.0))
        cv.ring(sx, sy, 30.6, 33.2, lambda dx, dy, d: mix((196, 199, 197), (120, 124, 124), (d - 30.6) / 2.6))
        # ticks
        for k in range(12):
            a = k * 30.0
            ax, ay = sx + math.sin(math.radians(a)) * 25.0, sy - math.cos(math.radians(a)) * 25.0
            bx, by = sx + math.sin(math.radians(a)) * 29.0, sy - math.cos(math.radians(a)) * 29.0
            if k % 3 == 0:
                cv.capsule(sx + math.sin(math.radians(a)) * 22.0, sy - math.cos(math.radians(a)) * 22.0,
                           bx, by, 1.35, 1.35, (228, 226, 216), 0.92)
            else:
                cv.capsule(ax, ay, bx, by, 0.65, 0.65, (200, 198, 188), 0.75)
    # hour markers: steel frame + lume bar
    steel, lume = (146, 151, 151), (242, 242, 236)
    for h in range(1, 12):
        ang = h * 30.0
        rect_marker(cv, ang, 104.0, 128.0, 4.0, 4.0, steel, lume, 1.8)
    # 12 o'clock double bar
    bar_marker(cv, 0.0, 104.0, 128.0, 4.3, 3.2, steel, lume)
    # rim around dial
    cv.ring(CX, CY, 139.6, 140.6, (96, 98, 96), 0.9)


def bake_octagon(cv, day, valid):
    # octagon steel bezel: flat sides at 163, corners clipped by a R=170 circle so the
    # whole silhouette stays inside the visible round screen (r~172) with no cut corner
    R_CIRC = 170.0
    R_OCT = 163.0 / math.cos(math.radians(22.5))  # apothem 163 -> circumradius 176.4
    GRAD_DEN = 2.0 * 170.0 * 0.72

    def steel(dx, dy, d):
        t = clamp((dx + dy) / GRAD_DEN + 0.5, 0.0, 1.0)
        c = mix((116, 122, 128), (182, 188, 192), t)
        # brushed streaks
        c = scalec(c, 1.0 + 0.035 * math.sin(dx * 0.55 - dy * 0.35) + 0.02 * math.sin(dx * 1.7 + 0.7))
        # specular band
        u = (dx * 0.58 + dy * 0.81 - 34.0) / 30.0
        c = addc(c, 26 * math.exp(-u * u), 26 * math.exp(-u * u), 26 * math.exp(-u * u))
        if d < 139.5:
            return None
        return c

    x0, x1 = int(CX - 179), int(CX + 179)
    for y in range(max(0, int(CY - 179)), min(H, int(CY + 180))):
        dy = y + 0.5 - CY
        for x in range(max(0, x0), min(W, x1 + 1)):
            dx = x + 0.5 - CX
            d = math.hypot(dx, dy)
            if d > R_CIRC + 0.5:
                continue
            s_oct = octagon_sdf(dx, dy, R_OCT)
            s_out = max(s_oct, d - R_CIRC)
            cov = clamp(0.5 - max(s_out, 138.0 - d), 0.0, 1.0)
            if cov <= 0.0:
                continue
            t = clamp((dx + dy) / GRAD_DEN + 0.5, 0.0, 1.0)
            c = mix((116, 122, 128), (182, 188, 192), t)
            c = scalec(c, 1.0 + 0.035 * math.sin(dx * 0.55 - dy * 0.35) + 0.02 * math.sin(dx * 1.7 + 0.7))
            u = (dx * 0.58 + dy * 0.81 - 34.0) / 30.0
            sp = 26.0 * math.exp(-u * u)
            c = addc(c, sp, sp, sp)
            if s_out > -3.0:
                c = addc(c, 22, 24, 26)
            if d - 138.0 < 3.0:
                c = scalec(c, 0.72)
            cv.put(x, y, c, cov)
    # dark inner lip + dial
    cv.ring(CX, CY, 136.0, 138.4, (52, 56, 62), 0.95)

    def dial(dx, dy, d):
        c = mix((15, 26, 38), (6, 11, 18), d / 136.0)
        k = 1.0 + 0.085 * math.sin(PI * dx / 6.0) * math.sin(PI * dy / 6.0)
        return scalec(c, k)

    cv.disc(CX, CY, 136.0, dial)
    # 8 hex screws at r=150 (inside the 168 flat sides)
    for k in range(8):
        ang = k * 45.0
        sx, sy = polar(ang, 150.0)
        pts = []
        for j in range(6):
            a = math.radians(ang + 30.0 + j * 60.0)
            pts.append((sx + math.cos(a) * 7.2, sy + math.sin(a) * 7.2))
        cv.poly(pts, (52, 56, 60), 1.0)
        pts = []
        for j in range(6):
            a = math.radians(ang + 30.0 + j * 60.0)
            pts.append((sx + math.cos(a) * 6.2, sy + math.sin(a) * 6.2))
        cv.poly(pts, (192, 197, 200), 1.0)
        cv.disc(sx, sy, 2.7, (34, 38, 42))
        cv.disc(sx - 0.8, sy - 0.8, 1.1, (150, 156, 160), 0.7)
    # hour markers
    steel, lume = (190, 197, 202), (205, 224, 240)
    for h in range(1, 12):
        if h == 3:
            continue
        rect_marker(cv, h * 30.0, 102.0, 126.0, 4.5, 4.5, steel, lume, 1.8)
    bar_marker(cv, 0.0, 104.0, 126.0, 4.4, 3.3, steel, lume)
    # date window
    date_window(cv, 270.0, 180.0, day, valid, (156, 163, 169), (238, 240, 238), (18, 22, 28))


def bake_oak(cv, day, valid):
    # olive CasiOak-style octagon: apothem 156 -> circumradius 168.8, all 8 corners stay
    # inside the visible circle (r~172) like emerald/panda (168), no clipping;
    # 8 faceted bezel faces, 4 screws, charcoal fine-ribbed dial, thick white lume bars,
    # 3 o'clock LCD date window.
    A_OUT = 156.0
    A_DIAL = 125.0
    R_OUT = A_OUT / math.cos(math.radians(22.5))
    R_DIAL = A_DIAL / math.cos(math.radians(22.5))
    LX, LY = -0.50, -0.86
    bd, bl = (36, 44, 34), (98, 108, 88)
    d0, d1 = (11, 14, 13), (23, 27, 23)
    for y in range(H):
        dy = y + 0.5 - CY
        for x in range(W):
            dx = x + 0.5 - CX
            if abs(dx) > 176 or abs(dy) > 176:
                continue
            s_out = octagon_sdf(dx, dy, R_OUT)
            if s_out > 1.0:
                continue
            cov = clamp(0.5 - s_out, 0.0, 1.0)
            s_in = octagon_sdf(dx, dy, R_DIAL)
            if s_in >= 0.0:
                ang = math.atan2(dy, dx)
                k = round(ang / (PI / 4.0))
                nk = k * PI / 4.0
                light = math.cos(nk) * LX + math.sin(nk) * LY
                lum = 0.5 + 0.5 * light
                c = mix(bd, bl, lum)
                c = scalec(c, 0.84 + 0.20 * clamp(s_in / (A_OUT - A_DIAL), 0.0, 1.0))
                fr = abs(((ang / (PI / 4.0)) + 0.5) % 1.0 - 0.5)
                if fr > 0.455:
                    c = scalec(c, 0.70)
                if 6.0 < s_in < 9.0:
                    c = addc(c, 10, 10, 10)
                if s_in < 4.0:
                    c = scalec(c, 0.55 + 0.11 * s_in)
                if s_out > -2.6:
                    c = addc(c, 24 * lum, 24 * lum, 25 * lum)
                cv.put(x, y, c, cov)
                if s_in > 0.0:
                    continue
            d = math.hypot(dx, dy)
            c = mix(d0, d1, clamp(d / 136.0, 0.0, 1.0))
            c = scalec(c, 1.0 + 0.045 * math.cos(2 * PI * (dy + 1.5) / 5.0))
            covd = clamp(0.5 - s_in, 0.0, 1.0)
            cv.put(x, y, c, cov * covd)
    # bezel screws on the four diagonals
    for ang in (45.0, 135.0, 225.0, 315.0):
        sx, sy = polar(ang, 140.5)
        cv.disc(sx, sy, 7.0, (18, 21, 24))
        cv.disc(sx + 0.5, sy + 0.5, 5.6, (70, 76, 82))
        cv.disc(sx, sy, 4.6, (98, 108, 88))
        cv.capsule(sx - 2.8, sy - 2.8, sx + 2.8, sy + 2.8, 0.8, 0.8, (26, 29, 32))
        cv.capsule(sx - 2.8, sy + 2.8, sx + 2.8, sy - 2.8, 0.8, 0.8, (26, 29, 32))
    # dial inner lip line
    for y in range(H):
        dy = y + 0.5 - CY
        for x in range(W):
            dx = x + 0.5 - CX
            s_in = octagon_sdf(dx, dy, R_DIAL)
            if -2.6 < s_in < 0.6:
                cov = clamp(min(0.5 - abs(s_in + 1.0) / 1.6, 0.5), 0.0, 1.0)
                cv.put(x, y, (4, 6, 8), 0.75 * cov)
    # thick white lume hour markers: 12 double bar, others single (3 o'clock = LCD)
    white, lume = (234, 239, 241), (206, 228, 246)
    for h in range(1, 12):
        if h == 3:
            continue
        arc_bar(cv, h * 30.0, 89.0, 119.0, 4.8, white, 1.0)
        arc_bar(cv, h * 30.0, 89.0, 119.0, 2.64, lume, 1.0)
    bar_marker(cv, 0.0, 89.0, 119.0, 6.6, 3.7, white, lume)
    # 3 o'clock LCD date window (46x28 rounded rect)
    lx, ly = 272.0, 180.0
    for y in range(int(ly - 16), int(ly + 16)):
        for x in range(int(lx - 26), int(lx + 26)):
            dx = x + 0.5 - lx
            dy = y + 0.5 - ly
            so = rrect_wh_sdf(dx, dy, 23.0, 14.0, 3.6)
            if so > 0.5:
                continue
            cvo = clamp(0.5 - so, 0.0, 1.0)
            si = rrect_wh_sdf(dx, dy, 20.25, 11.25, 2.25)
            if si < -0.25:
                c = mix((150, 162, 150), (184, 194, 182), clamp((dy + 11.25) / 22.5, 0.0, 1.0))
                cv.put(x, y, c, cvo)
            else:
                cv.put(x, y, (52, 58, 62), cvo)
    txt = f"{day:02d}" if valid else "--"
    cv.text(lx, ly, txt, 2, (18, 24, 20))


# ---------------- MR-G Gassan (MRG-G2000GA-1ADR) ----------------
# 布局按官方正面图换算（表盘半径 115，比例尺 = 115/320）：小盘中心距 0.41/0.55/0.51 盘径、半径 0.26/0.30/0.30；
# 时标 r 约 0.76..0.98 盘径、宽 15..17；LCD 近方形 30x36 贴 3 点位边缘；日期窗半对角 15.6。
MRG_CASE = 170.8     # deep-violet Cobarion titanium case rim
MRG_A = 153.5        # brushed bezel octagon apothem
MRG_GUN = 158.5      # dark gunmetal mounting frame octagon apothem
MRG_CRY = 126.0      # crystal / rehaut outer edge
MRG_DIAL = 115.0     # flat dial radius (rehaut 115..126)
MRG_BEV = 133.5      # polished conical bevel ends / brushed bezel starts
P24 = (180.0, 133.0)
PWT = (117.5, 188.0)
P6 = (180.0, 238.0)
PLCD = (270.0, 180.0)
PDATE = (244.0, 219.0)
R24 = 30.0
RWT = 34.5
R6 = 34.5


# ---- stroke (vector) font: cap height 7 units, y up ----
def _ell(cx, cy, rx, ry, a0, a1, n=10):
    return [(cx + rx * math.cos(math.radians(a0 + (a1 - a0) * i / n)),
             cy + ry * math.sin(math.radians(a0 + (a1 - a0) * i / n))) for i in range(n + 1)]


GLYPHS = {
    "A": (4.4, [[(0, 0), (0, 4.9), (2.2, 7), (2.2, 7), (4.4, 4.9), (4.4, 0)], [(0.5, 2.5), (3.9, 2.5)]]),
    "B": (4.2, [[(0, 0), (0, 7)],
                [(0.2, 7)] + _ell(2.0, 5.25, 1.9, 1.75, 90, -90, 10) + [(0.2, 3.5)],
                [(0.2, 3.5)] + _ell(2.05, 1.8, 2.05, 1.8, 90, -90, 10) + [(0.2, 0)]]),
    "C": (4.3, [_ell(2.25, 3.5, 2.25, 3.5, 45, 315, 16)]),
    "D": (4.2, [[(0, 0), (0, 7), (0.3, 7)] + _ell(1.0, 3.5, 3.2, 3.5, 90, -90, 14) + [(0.3, 0)]]),
    "E": (3.9, [[(3.9, 0), (0, 0), (0, 7), (3.9, 7)], [(0, 3.55), (3.2, 3.55)]]),
    "F": (3.8, [[(3.8, 7), (0, 7), (0, 0)], [(0, 3.55), (3.1, 3.55)]]),
    "G": (4.4, [_ell(2.2, 3.5, 2.2, 3.5, 48, 360, 16) + [(4.4, 3.5), (2.6, 3.5)]]),
    "H": (4.2, [[(0, 0), (0, 7)], [(4.2, 0), (4.2, 7)], [(0, 3.55), (4.2, 3.55)]]),
    "I": (1.0, [[(0.5, 0), (0.5, 7)]]),
    "J": (3.4, [[(3.4, 7), (3.4, 1.9)] + _ell(1.7, 1.9, 1.7, 1.9, 0, -180, 10)]),
    "K": (4.2, [[(0, 0), (0, 7)], [(4.2, 7), (0, 3.0)], [(1.6, 4.1), (4.2, 0)]]),
    "L": (3.6, [[(0, 7), (0, 0), (3.6, 0)]]),
    "M": (5.2, [[(0, 0), (0, 7), (2.6, 1.4), (5.2, 7), (5.2, 0)]]),
    "N": (4.2, [[(0, 0), (0, 7), (4.2, 0), (4.2, 7)]]),
    "O": (4.4, [_ell(2.2, 3.5, 2.2, 3.5, 0, 360, 18)]),
    "P": (4.2, [[(0, 0), (0, 7)], [(0.2, 7)] + _ell(1.95, 5.15, 1.95, 1.85, 90, -90, 10) + [(0.2, 3.3)]]),
    "Q": (4.5, [_ell(2.2, 3.5, 2.2, 3.5, 0, 360, 18), [(2.6, 1.6), (4.4, -0.1)]]),
    "R": (4.2, [[(0, 0), (0, 7)], [(0.2, 7)] + _ell(1.95, 5.15, 1.95, 1.85, 90, -90, 10) + [(0.2, 3.3)],
                [(2.0, 3.3), (4.2, 0)]]),
    "S": (4.2, [_ell(2.1, 5.25, 2.1, 1.75, 30, 250, 12) + _ell(2.1, 1.8, 2.1, 1.8, 110, 340, 14)]),
    "T": (4.2, [[(0, 7), (4.2, 7)], [(2.1, 7), (2.1, 0)]]),
    "U": (4.2, [[(0, 7), (0, 2.3)] + _ell(2.1, 2.3, 2.1, 2.3, 180, 360, 10) + [(4.2, 7)]]),
    "V": (4.4, [[(0, 7), (2.2, 0), (4.4, 7)]]),
    "W": (5.4, [[(0, 7), (1.15, 0), (2.7, 5.0), (4.25, 0), (5.4, 7)]]),
    "X": (4.2, [[(0, 0), (4.2, 7)], [(0, 7), (4.2, 0)]]),
    "Y": (4.4, [[(0, 7), (2.2, 3.3)], [(4.4, 7), (2.2, 3.3)], [(2.2, 3.3), (2.2, 0)]]),
    "Z": (4.2, [[(0, 7), (4.2, 7), (0, 0), (4.2, 0)]]),
    "-": (2.6, [[(0, 3.6), (2.6, 3.6)]]),
    ".": (0.8, [[(0.4, 0.4), (0.4, 0.4)]]),
    "0": (4.2, [_ell(2.1, 3.5, 2.1, 3.5, 0, 360, 18)]),
    "1": (3.6, [[(0.7, 5.4), (2.1, 7), (2.1, 0)], [(0.4, 0), (3.6, 0)]]),
    "2": (4.2, [_ell(2.1, 5.2, 2.1, 1.8, 168, -32, 12) + [(0, 0), (4.2, 0)]]),
    "3": (4.2, [_ell(2.1, 5.25, 2.05, 1.75, 150, -75, 10) + _ell(2.1, 1.85, 2.1, 1.85, 85, -155, 12)]),
    "4": (4.2, [[(3.1, 0), (3.1, 7), (0, 2.3), (4.2, 2.3)]]),
    "5": (4.2, [[(3.9, 7), (0.35, 7), (0.2, 4.35), (1.2, 4.55)] + _ell(2.05, 2.35, 2.1, 2.35, 125, -140, 12)]),
    "6": (4.2, [_ell(2.1, 2.25, 2.1, 2.25, 0, 360, 14), [(0.1, 3.5)] + _ell(2.2, 4.5, 2.05, 2.15, 175, 60, 10)]),
    "7": (4.2, [[(0, 7), (4.2, 7), (1.7, 0)]]),
    "8": (4.2, [_ell(2.1, 5.25, 1.95, 1.75, 0, 360, 14), _ell(2.1, 1.85, 2.1, 1.85, 0, 360, 14)]),
    "9": (4.2, [_ell(2.1, 4.75, 2.1, 2.25, 0, 360, 14), [(4.2, 3.5)] + _ell(2.1, 2.5, 2.0, 2.1, 5, -115, 10)]),
    " ": (2.2, []),
}


def _sf_glyphs(s):
    out = []
    for ch in s:
        g = GLYPHS.get(ch)
        out.append((g if g else GLYPHS["-"]))
    return out


def _sf_add(segs, pts, r):
    if len(pts) == 1:
        segs.append((pts[0][0], pts[0][1], pts[0][0], pts[0][1], r))
        return
    for i in range(len(pts) - 1):
        segs.append((pts[i][0], pts[i][1], pts[i + 1][0], pts[i + 1][1], r))


def _sf_raster(cv, segs, col, a=1.0):
    """Rasterize a whole stroke run with one blend per pixel (min SDF over all segments)."""
    if not segs:
        return
    bbs = []
    x0 = y0 = 1e9
    x1 = y1 = -1e9
    rmax = 0.0
    for (ax, ay, bx, by, r) in segs:
        mnx = (ax if ax < bx else bx) - r
        mxx = (ax if ax > bx else bx) + r
        mny = (ay if ay < by else by) - r
        mxy = (ay if ay > by else by) + r
        bbs.append((ax, ay, bx, by, r, mnx, mny, mxx, mxy))
        if mnx < x0: x0 = mnx
        if mny < y0: y0 = mny
        if mxx > x1: x1 = mxx
        if mxy > y1: y1 = mxy
        if r > rmax: rmax = r
    xi0 = max(0, int(math.floor(x0 - 1.0)))
    xi1 = min(W - 1, int(math.ceil(x1 + 1.0)))
    yi0 = max(0, int(math.floor(y0 - 1.0)))
    yi1 = min(H - 1, int(math.ceil(y1 + 1.0)))
    inv = [(ax, ay, bx, by, r, 1.0 / ((bx - ax) ** 2 + (by - ay) ** 2 + 1e-12), mnx, mny, mxx, mxy)
           for (ax, ay, bx, by, r, mnx, mny, mxx, mxy) in bbs]
    for y in range(yi0, yi1 + 1):
        py = y + 0.5
        for x in range(xi0, xi1 + 1):
            px = x + 0.5
            sd = 1e9
            for (ax, ay, bx, by, r, il2, mnx, mny, mxx, mxy) in inv:
                if px < mnx - sd or px > mxx + sd or py < mny - sd or py > mxy + sd:
                    continue
                ex = bx - ax
                ey = by - ay
                t = ((px - ax) * ex + (py - ay) * ey) * il2
                if t < 0.0:
                    t = 0.0
                elif t > 1.0:
                    t = 1.0
                qx = px - ax - ex * t
                qy = py - ay - ey * t
                d = math.hypot(qx, qy) - r
                if d < sd:
                    sd = d
            if sd < 0.5:
                cov = 0.5 - sd
                if cov > 1.0:
                    cov = 1.0
                cv.put(x, y, col, a * cov)


def sf_text(cv, cx, cy, s, cap, r, col, gap=1.5, shadow=None, hi=None):
    """Stroke text centered at (cx, cy); r = stroke half width in px."""
    sc = cap / 7.0
    gs = _sf_glyphs(s)
    total = sum(g[0] for g in gs) * sc + gap * (len(s) - 1)
    passes = []
    if shadow is not None:
        sh = 0.70 * max(0.55, r)
        passes.append((shadow, sh, sh))
    if hi is not None:
        passes.append((hi, -0.5, -0.5))
    passes.append((col, 0.0, 0.0))
    for pcol, ox, oy in passes:
        x = cx - total / 2.0
        for g in gs:
            segs = []
            w, polys = g
            for poly in polys:
                pts = [(x + px * sc + ox, cy + (3.5 - py) * sc + oy) for (px, py) in poly]
                _sf_add(segs, pts, r)
            x += w * sc + gap
            _sf_raster(cv, segs, pcol)


def sf_arc(cv, s, ang_c, rr, cap, r, col, gap=2.0, bottom=False, ocx=CX, ocy=CY, shadow=None, hi=None):
    """Stroke text along a circle; bottom=True keeps glyphs upright on the lower arc."""
    sc = cap / 7.0
    gs = _sf_glyphs(s)
    ws = [g[0] * sc for g in gs]
    total = sum(ws) + gap * (len(s) - 1)
    ang = math.radians(ang_c)
    passes = []
    if shadow is not None:
        sh = 0.70 * max(0.55, r)
        passes.append((shadow, sh, sh))
    if hi is not None:
        passes.append((hi, -0.5, -0.5))
    passes.append((col, 0.0, 0.0))
    for pcol, ox, oy in passes:
        acc = 0.0
        for g, w in zip(gs, ws):
            segs = []
            wu, polys = g
            off = acc + w / 2.0 - total / 2.0
            if bottom:
                phi = ang - off / rr
                rx, ry = math.sin(phi), -math.cos(phi)
                px, py = ocx + rx * rr, ocy + ry * rr
                ux, uy = -math.cos(phi), -math.sin(phi)
                vx, vy = -rx, -ry
            else:
                phi = ang + off / rr
                rx, ry = math.sin(phi), -math.cos(phi)
                px, py = ocx + rx * rr, ocy + ry * rr
                ux, uy = math.cos(phi), math.sin(phi)
                vx, vy = rx, ry
            for poly in polys:
                pts = []
                for (gx, gy) in poly:
                    lu = (gx - wu / 2.0) * sc
                    lv = (gy - 3.5) * sc
                    pts.append((px + ux * lu + vx * lv + ox, py + uy * lu + vy * lv + oy))
                _sf_add(segs, pts, r)
            acc += w + gap
            _sf_raster(cv, segs, pcol)


def oct_sdf(dx, dy, A):
    sd = -1e9
    for k in range(8):
        a = math.radians(k * 45.0)
        d = dx * math.cos(a) + dy * math.sin(a) - A
        if d > sd:
            sd = d
    return sd


def oct_facet(dx, dy):
    """Nearest octagon facet normal angle (screen radians)."""
    best, ba = -1e9, 0.0
    for k in range(8):
        a = math.radians(k * 45.0)
        d = dx * math.cos(a) + dy * math.sin(a)
        if d > best:
            best, ba = d, a
    return ba


def purple_col(dx, dy, d):
    """Deep-violet Cobarion case: smooth low-frequency mottling (no high-freq checkerboard)."""
    t = clamp(0.5 + (dx * 0.55 + dy * 0.83) / 342.0, 0.0, 1.0)
    c = mix((152, 88, 174), (34, 15, 45), t)
    m = 0.62 * math.sin(dx * 0.085 + dy * 0.125 + 0.7) + 0.38 * math.sin(dx * 0.145 - dy * 0.11 + 2.1)
    c = scalec(c, 0.93 + 0.12 * m)
    lt = clamp((-dx * 0.6 - dy * 0.8) / 242.0, 0.0, 1.0)
    c = addc(c, 22 * lt * lt, 15 * lt * lt, 24 * lt * lt)
    if d > 166:
        c = scalec(c, 0.50 + 0.50 * clamp(1.0 - (d - 166.0) / 5.5, 0.0, 1.0))
    return c


def gun_col(dx, dy, d, sd):
    fa = oct_facet(dx, dy)
    lit = clamp(0.5 + 0.5 * math.cos(fa - math.radians(225.0)), 0.0, 1.0)
    t = clamp(0.5 + (dx * 0.55 + dy * 0.83) / 342.0, 0.0, 1.0)
    c = mix((78, 82, 92), (18, 20, 25), t)
    c = scalec(c, 0.78 + 0.40 * lit)
    if sd > -1.6:
        c = mix(c, (128, 132, 140), clamp(1.0 - (-sd) / 1.6, 0.0, 1.0) * 0.65)
    elif sd < -4.4:
        c = scalec(c, 0.55)
    return c


def bezel_col(dx, dy, d, sd):
    if d < MRG_BEV:
        # dark sloped seat under the crystal edge, with a thin polished chamfer line
        t = clamp((d - MRG_CRY) / (MRG_BEV - MRG_CRY), 0.0, 1.0)
        c = mix((12, 14, 21), (46, 50, 62), t)
        la = math.cos(math.radians(math.degrees(math.atan2(dy, dx)) + 135.0))
        k = clamp(0.5 + 0.5 * la, 0.0, 1.0)
        if d < MRG_CRY + 1.5:
            c = mix(c, (196, 202, 212), clamp(1.0 - (d - MRG_CRY) / 1.5, 0.0, 1.0) * (0.55 + 0.45 * k))
        elif t > 0.86:
            c = mix(c, (96, 102, 114), (t - 0.86) / 0.14 * (0.35 + 0.45 * k))
        return c
    t = clamp(0.5 + (dx * 0.55 + dy * 0.83) / 342.0, 0.0, 1.0)
    c = mix((100, 104, 113), (26, 28, 34), t)
    fa = oct_facet(dx, dy)
    lit = clamp(0.5 + 0.5 * math.cos(fa - math.radians(225.0)), 0.0, 1.0)
    c = scalec(c, 0.70 + 0.38 * lit)
    along = -dx * math.sin(fa) + dy * math.cos(fa)
    br = math.sin(along * 2.9 + fa * 3.0) * 0.55 + math.sin(along * 6.3 + d * 0.20) * 0.30 + \
         math.sin(d * 4.1 + fa * 5.0) * 0.15
    c = scalec(c, 1.0 + 0.090 * br)
    hl = clamp((-dx - dy) / 241.0, 0.0, 1.0)
    c = addc(c, 34 * hl * hl * hl, 36 * hl * hl * hl, 38 * hl * hl * hl)
    if sd > -2.8:
        e = clamp((sd + 2.8) / 2.8, 0.0, 1.0)
        if lit > 0.55:
            c = mix(c, (212, 217, 222), e * 0.82)
        else:
            c = mix(c, (12, 14, 19), e * 0.88)
    if sd > -0.55:
        c = (18, 20, 25)
    return c


def rehaut_col(dx, dy, d):
    t = (d - MRG_DIAL) / (MRG_CRY - MRG_DIAL)
    lt = clamp(0.5 - (dx * 0.5 + dy * 0.8) / 150.0, 0.0, 1.0)
    c = mix((8, 10, 16), (42, 47, 62), lt * (0.30 + 0.70 * t))
    if d > MRG_CRY - 1.8:
        c = mix(c, (160, 166, 178), clamp((d - (MRG_CRY - 1.8)) / 1.4, 0.0, 1.0) * 0.60)
    if d < MRG_DIAL + 1.6:
        c = scalec(c, 0.35)
    return c


def dial_col(dx, dy, d):
    lt = clamp(0.5 - (dx * 0.55 + dy * 0.80) / 115.0 * 0.62, 0.0, 1.0)
    c = mix((11, 15, 30), (50, 60, 92), lt)
    g = math.sin(dx * 1.95 + 0.6 * math.sin(dy * 0.10)) * 0.5 + 0.5
    c = scalec(c, 0.93 + 0.10 * g)
    c = addc(c, 4 * lt * lt, 6 * lt * lt, 10 * lt * lt)
    c = scalec(c, 1.0 + 0.12 * clamp(1.0 - d / 115.0, 0.0, 1.0) ** 2)
    if d > 108.0:
        c = scalec(c, 0.45 + 0.55 * clamp((MRG_DIAL - d) / 7.0, 0.0, 1.0))
    return c


def red_col(dx, dy, d, r0, r1):
    t = clamp(0.5 - (dx * 0.6 + dy * 0.8) / (r1 * 1.05) * 0.62, 0.0, 1.0)
    edge = clamp((d - r0) / (r1 - r0), 0.0, 1.0)
    bevel = 0.74 + 0.40 * math.sin(math.pi * edge)
    hl = clamp(1.0 - abs((dx * 0.62 + dy * 0.78) / r1 + 0.42) * 1.8, 0.0, 1.0)
    c = mix((92, 8, 14), (202, 32, 40), 0.26 + 0.74 * t)
    c = scalec(c, bevel * 0.90 + 0.14 * hl)
    c = addc(c, 44 * hl, 18 * hl, 14 * hl)
    return c


def gold_col(dx, dy, d=30.0):
    hl = clamp(0.5 - (dx * 0.6 + dy * 0.8) / 30.0, 0.0, 1.0)
    return mix((76, 100, 46), (236, 214, 118), hl)


def sub_paint(cv, cx, cy, R, rr0, rr1, gw, disc_fn, ring_fn=None):
    """One-pass subdial: outer gold rim / ring / inner gold line / inner disc (AA on outer edge)."""
    ri = rr0 - gw
    if ring_fn is None:
        def ring_fn(dx, dy, d):
            return red_col(dx, dy, d, rr0, rr1)
    x0 = int(math.floor(cx - R - 1.5))
    x1 = int(math.ceil(cx + R + 1.5))
    y0 = int(math.floor(cy - R - 1.5))
    y1 = int(math.ceil(cy + R + 1.5))
    for y in range(y0, y1 + 1):
        dy = y + 0.5 - cy
        for x in range(x0, x1 + 1):
            dx = x + 0.5 - cx
            d = math.hypot(dx, dy)
            if d > R + 0.6:
                continue
            cov = clamp(R - d + 0.5, 0.0, 1.0)
            if d > rr1 + 0.5:
                c = gold_col(dx, dy, d)
            elif d > rr1 - 0.5:
                c = mix(gold_col(dx, dy, d), ring_fn(dx, dy, d), clamp(rr1 + 0.5 - d, 0.0, 1.0))
            elif d > rr0 + 0.5:
                c = ring_fn(dx, dy, d)
            elif d > rr0 - 0.5:
                c = mix(ring_fn(dx, dy, d), gold_col(dx, dy, d), clamp(rr0 + 0.5 - d, 0.0, 1.0))
            elif d > ri + 0.5:
                c = gold_col(dx, dy, d)
            elif d > ri - 0.5:
                c = mix(gold_col(dx, dy, d), disc_fn(dx, dy, d), clamp(ri + 0.5 - d, 0.0, 1.0))
            else:
                c = disc_fn(dx, dy, d)
            cv.put(x, y, c, cov)


def sub_baton(cv, cx, cy, ang, r0, r1, hw, col=(238, 242, 246)):
    """Raised white bar hour index on a subdial."""
    a = math.radians(ang)
    ux, uy = math.sin(a), -math.cos(a)
    p0x, p0y = cx + ux * r0, cy + uy * r0
    p1x, p1y = cx + ux * r1, cy + uy * r1
    cv.capsule(p0x + 0.7, p0y + 0.9, p1x + 0.7, p1y + 0.9, hw + 0.9, hw + 0.9, (4, 5, 9), 0.55)
    cv.capsule(p0x, p0y, p1x, p1y, hw + 0.55, hw + 0.55, (112, 116, 128), 0.95)
    cv.capsule(p0x, p0y, p1x, p1y, hw, hw, col, 1.0)


def globe(cv, cx, cy, R):
    lons = (-60.0, -30.0, 0.0, 30.0, 60.0)
    lats = (-60.0, -30.0, 0.0, 30.0, 60.0)
    for y in range(int(cy - R - 1), int(cy + R + 2)):
        for x in range(int(cx - R - 1), int(cx + R + 2)):
            dx = x + 0.5 - cx
            dy = y + 0.5 - cy
            d = math.hypot(dx, dy)
            cov = clamp(R - d + 0.5, 0.0, 1.0)
            if cov <= 0.0:
                continue
            u = dx / R
            v = dy / R
            lit = clamp(0.52 - 0.62 * (u * 0.55 + v * 0.80) + 0.22 * math.sqrt(max(0.0, 1.0 - u * u - v * v)),
                        0.0, 1.0)
            c = mix((8, 13, 27), (58, 82, 112), lit)
            line = False
            if u * u + v * v < 1.02:
                for la in lats:
                    if abs(v - math.sin(math.radians(la))) * R < 0.42:
                        line = True
                        break
                if not line:
                    sv = math.sqrt(max(0.0, 1.0 - v * v))
                    for lo in lons:
                        if abs(u - math.sin(math.radians(lo)) * sv) < 0.42 / R * max(0.55, sv) * 1.25:
                            line = True
                            break
            if line:
                c = mix(c, (166, 180, 198), 0.74)
            gl = clamp(1.0 - math.hypot(u + 0.36, v + 0.30) / 0.42, 0.0, 1.0)
            c = addc(c, 60 * gl * gl, 66 * gl * gl, 74 * gl * gl)
            if d > R - 1.2:
                c = scalec(c, 0.45)
            cv.put(x, y, c, cov)


def _rr_sd(u, v, r0, r1, hw, cr):
    qx = abs(u) - (hw - cr)
    qy = max(r0 + cr - v, v - (r1 - cr))
    return min(max(qx, qy), 0.0) + math.hypot(max(qx, 0.0), max(qy, 0.0)) - cr


def mrg_marker(cv, ang, r0, r1, off=0.0, hw0=7.6, hw1=8.4):
    """Chunky raised red-framed lume marker: drop shadow, beveled metal frame, convex lume inlay."""
    a = math.radians(ang)
    rax, ray = math.sin(a), -math.cos(a)
    tax, tay = math.cos(a), math.sin(a)
    for sgn in ((-1.0, 1.0) if off > 0 else (0.0,)):
        p0x, p0y = polar(ang, r0 - 4.0)
        p1x, p1y = polar(ang, r1 + 4.0)
        mg = 15.0 + off
        x0 = int(min(p0x, p1x) - mg)
        x1 = int(max(p0x, p1x) + mg)
        y0 = int(min(p0y, p1y) - mg)
        y1 = int(max(p0y, p1y) + mg)
        for y in range(y0, y1 + 1):
            for x in range(x0, x1 + 1):
                px = x + 0.5 - CX
                py = y + 0.5 - CY
                v = px * rax + py * ray
                u = px * tax + py * tay - off * sgn
                # soft drop shadow offset down-right (screen +2.0, +2.6)
                su = u - (2.0 * tax + 2.6 * tay)
                sv = v - (2.0 * rax + 2.6 * ray)
                if r0 - 2.5 <= sv <= r1 + 4.0 and abs(su) < 14.0:
                    tv_s = clamp((sv - r0) / (r1 - r0), 0.0, 1.0)
                    hw_s = hw0 + (hw1 - hw0) * tv_s
                    sds = _rr_sd(su, sv, r0, r1, hw_s, 2.8) - 1.2
                    if sds < 0.5:
                        sc = 0.5 - sds
                        cv.put(x, y, (3, 4, 7), (1.0 if sc > 1.0 else sc) * 0.52)
                if v < r0 - 1.5 or v > r1 + 1.5 or abs(u) > hw1 + 2.0:
                    continue
                tv = clamp((v - r0) / (r1 - r0), 0.0, 1.0)
                hw = hw0 + (hw1 - hw0) * tv
                sd = _rr_sd(u, v, r0, r1, hw, 2.8)
                if sd > 0.5:
                    continue
                cov = clamp(0.5 - sd, 0.0, 1.0)
                fw = 3.50
                lhw = hw - fw
                lr0, lr1 = r0 + fw + 0.2, r1 - fw - 0.2
                lsd = _rr_sd(u, v, lr0, lr1, lhw, 1.4)
                depth = -sd
                # --- red metal frame (bevel + lip next to the lume inlay) ---
                lt = clamp(0.5 - u * 0.075 - (tv - 0.5) * 0.55, 0.0, 1.0)
                fc = mix((104, 10, 17), (212, 40, 44), 0.22 + 0.82 * lt)
                if 0.0 <= lsd < 1.4:                      # groove shadow around the inlay
                    fc = mix(fc, (28, 3, 6), clamp(1.0 - lsd / 1.4, 0.0, 1.0) * 0.88)
                if depth < 2.2:
                    b = 1.0 - depth / 2.2
                    lit = clamp(0.5 - u * 0.09 - (tv - 0.5) * 0.66, 0.0, 1.0)
                    if lit > 0.52:
                        fc = mix(fc, (252, 138, 112), (lit - 0.28) * b * 0.85)
                    else:
                        fc = mix(fc, (48, 4, 8), (0.52 - lit) * b * 0.95)
                elif lsd < 2.0:
                    lip = clamp(1.0 - (lsd - 0.5) / 1.5, 0.0, 1.0)
                    lit = clamp(0.5 - u * 0.11 - (tv - 0.5) * 0.85, 0.0, 1.0)
                    if lsd < 0.5:
                        fc = (16, 3, 5)
                    elif lit > 0.5:
                        fc = mix(fc, (250, 122, 98), lip * 0.55)
                    else:
                        fc = mix(fc, (44, 3, 7), lip * 0.75)
                # --- lume inlay (smooth AA against the frame) ---
                cov_l = clamp(0.5 - lsd, 0.0, 1.0)
                if cov_l > 0.0:
                    wall = clamp((lsd + 2.4) / 2.4, 0.0, 1.0)          # 0 at deep centre, 1 at the rim
                    top = clamp(0.5 - u * 0.10 - (tv - 0.5) * 0.85, 0.0, 1.0)
                    lc = mix((226, 231, 225), (252, 253, 248), top)
                    if wall > 0.0:
                        sidec = mix((92, 104, 98), (168, 178, 170), top)
                        lc = mix(lc, sidec, wall * wall * 0.75)
                    spec = clamp(1.0 - abs(u + lhw * 0.36) / max(1.0, lhw * 0.80), 0.0, 1.0) * \
                           clamp(1.0 - abs(tv - 0.32) / 0.30, 0.0, 1.0)
                    lc = addc(lc, 6 * spec, 6 * spec, 6 * spec)
                    c = mix(fc, lc, cov_l)
                else:
                    c = fc
                cv.put(x, y, c, cov)


def screw(cv, sx, sy, ang):
    cv.disc(sx, sy, 14.2, lambda dx, dy, d: mix((118, 123, 132), (22, 24, 30),
                                                clamp(0.5 - (dx * 0.5 + dy * 0.86) / 30.0, 0.0, 1.0)))
    cv.disc(sx, sy, 12.4, lambda dx, dy, d: mix((40, 43, 50), (140, 146, 156),
                                                clamp(0.5 - (dx * 0.5 + dy * 0.86) / 24.8 * 0.95, 0.0, 1.0)))
    for y in range(int(sy - 12), int(sy + 13)):
        for x in range(int(sx - 12), int(sx + 13)):
            dx = x + 0.5 - sx
            dy = y + 0.5 - sy
            d = math.hypot(dx, dy)
            if d > 11.2:
                continue
            cov = clamp(10.7 - d + 0.5, 0.0, 1.0)
            lt = clamp(0.5 - (dx * 0.5 + dy * 0.86) / 22.0, 0.0, 1.0)
            c = mix((46, 50, 58), (128, 134, 146), lt)
            c = scalec(c, 0.92 + 0.08 * math.sin(d * 3.4 + 0.6))
            if d < 2.2:
                c = scalec(c, 0.62)
            cv.put(x, y, c, cov)
    ca = math.radians(ang * 0.5 + 24.0)
    ux, uy = math.cos(ca), math.sin(ca)
    vx, vy = -uy, ux
    for (uxx, uyy, L, hw) in ((ux, uy, 8.9, 1.95), (vx, vy, 8.3, 1.85)):
        cv.capsule(sx - uxx * L - 0.45, sy - uyy * L - 0.45, sx + uxx * L - 0.45, sy + uyy * L - 0.45,
                   hw + 0.50, hw + 0.50, (170, 174, 182), 0.50)
    for (uxx, uyy, L, hw) in ((ux, uy, 8.4, 1.8), (vx, vy, 7.8, 1.7)):
        cv.capsule(sx - uxx * L, sy - uyy * L, sx + uxx * L, sy + uyy * L, hw, hw, (16, 18, 22))
    cv.disc(sx, sy, 2.6, (12, 14, 18))


def bake_mrg(cv, day, valid, wday=0):
    # ---------- 1) base pass: violet case / gunmetal frame / octagon bezel / crystal / dial (single blend) ----------
    for y in range(H):
        dy = y + 0.5 - CY
        if abs(dy) > MRG_CASE + 1:
            continue
        for x in range(W):
            dx = x + 0.5 - CX
            if abs(dx) > MRG_CASE + 1:
                continue
            d = math.hypot(dx, dy)
            if d > MRG_CASE + 0.5:
                continue
            ccase = clamp(MRG_CASE - d + 0.5, 0.0, 1.0)
            if d < MRG_CRY - 1.0:
                cv.put(x, y, rehaut_col(dx, dy, d) if d >= MRG_DIAL else dial_col(dx, dy, d), 1.0)
                continue
            c = purple_col(dx, dy, d)
            if d > MRG_CRY - 1.5:
                sg = oct_sdf(dx, dy, MRG_GUN)
                if sg < 0.5:
                    c = mix(c, gun_col(dx, dy, d, sg), clamp(0.5 - sg, 0.0, 1.0))
                    so = oct_sdf(dx, dy, MRG_A)
                    if so < 0.5:
                        c = mix(c, bezel_col(dx, dy, d, so), clamp(0.5 - so, 0.0, 1.0))
                else:
                    so = oct_sdf(dx, dy, MRG_A)
                    if so < 0.5:
                        c = mix(c, bezel_col(dx, dy, d, so), clamp(0.5 - so, 0.0, 1.0))
            if d < MRG_CRY + 1.0:
                cov = clamp(MRG_CRY - d + 0.5, 0.0, 1.0)
                dc = rehaut_col(dx, dy, d) if d >= MRG_DIAL else dial_col(dx, dy, d)
                c = mix(c, dc, cov)
            cv.put(x, y, c, ccase)

    # ---------- 2) rehaut minute track + function labels ----------
    for k in range(1, 60):
        if k % 5 == 0:
            arc_bar(cv, k * 6.0, 120.2, 124.8, 0.95, (206, 210, 220), 0.94)
        else:
            arc_bar(cv, k * 6.0, 122.4, 124.8, 0.50, (150, 156, 170), 0.70)
    for (s, a, r, cap) in [("C", -21.0, 117.6, 4.2), ("TIME", 17.0, 117.4, 3.6), ("M", 30.0, 117.6, 4.0),
                           ("H", 40.0, 117.6, 4.0), ("L", -33.0, 117.6, 4.0), ("R", -42.0, 117.6, 4.0),
                           ("OFF", -137.0, 117.4, 3.6), ("ON", -158.0, 117.4, 3.6),
                           ("NO", 161.0, 117.4, 3.6), ("YES", 138.0, 117.4, 3.6)]:
        sf_arc(cv, s, a, r, cap + 0.2, 0.58, (198, 202, 212), gap=1.3)

    # ---------- 3) 12 o'clock 24-hour subdial ----------
    x, y = P24
    R = R24
    rr1 = R - 1.0
    rr0 = rr1 - 5.6
    ri = rr0 - 0.9

    def d24(dx, dy, d):
        c = mix((10, 13, 24), (40, 48, 72), clamp(0.5 - (dx * 0.55 + dy * 0.8) / (2 * ri) * 0.78, 0.0, 1.0))
        c = scalec(c, 0.95 + 0.07 * (math.sin(d * 2.4) * 0.5 + 0.5))
        return c

    def r24(dx, dy, d):
        lt = clamp(0.5 - (dx * 0.55 + dy * 0.82) / (R * 1.4), 0.0, 1.0)
        e = clamp((d - rr0) / (rr1 - rr0), 0.0, 1.0)
        c = mix((56, 8, 12), (152, 26, 32), 0.20 + 0.80 * lt)
        return scalec(c, 0.78 + 0.36 * math.sin(math.pi * e))

    sub_paint(cv, x, y, R, rr0, rr1, 0.9, d24, r24)
    for k in range(12):
        if k % 6 == 0:
            continue
        sub_baton(cv, x, y, k * 30.0, 15.0, 21.2, 1.05)
    sf_text(cv, x, y - 13.6, "24", 6.0, 0.96, (240, 243, 247), gap=0.9, shadow=(6, 8, 12))
    sf_text(cv, x, y + 13.8, "12", 6.2, 0.98, (240, 243, 247), gap=0.9, shadow=(6, 8, 12))

    # ---------- 4) world-time subdial: white weekday/LMH arc text ON the red ring + globe ----------
    x, y = PWT
    R = RWT
    rr1 = R - 1.0
    rr0 = rr1 - 9.0
    ri = rr0 - 0.9

    def dwt(dx, dy, d):
        c = mix((8, 12, 22), (50, 58, 80), clamp(0.5 - (dx * 0.55 + dy * 0.8) / (2 * ri) * 0.80, 0.0, 1.0))
        c = scalec(c, 1.0 + 0.02 * math.sin(d * 1.8))
        if d > ri - 1.8:                     # inner shadow under the ring
            c = scalec(c, 0.62 + 0.38 * clamp((ri - d) / 1.8, 0.0, 1.0))
        return c

    sub_paint(cv, x, y, R, rr0, rr1, 0.9, dwt)
    globe(cv, x, y + 0.4, 17.4)
    rtxt = (rr0 + rr1) / 2.0
    sf_arc(cv, "SMTWTFS", 0.0, rtxt, 4.7, 0.82, (250, 250, 247), gap=3.0, ocx=x, ocy=y, shadow=(66, 4, 8))
    sf_arc(cv, "LMH", 180.0, rtxt, 4.7, 0.82, (250, 250, 247), gap=4.8, bottom=True, ocx=x, ocy=y,
           shadow=(66, 4, 8))
    for (s, ang, cap) in (("N", 0.0, 3.0), ("LAT.", 62.0, 2.5), ("DST", 100.0, 2.5),
                          ("STD", 140.0, 2.5), ("AT", 172.0, 2.5), ("PM", 205.0, 2.5)):
        px, py = x + math.sin(math.radians(ang)) * 20.7, y - math.cos(math.radians(ang)) * 20.7
        sf_text(cv, px, py, s, cap, 0.40, (232, 236, 243), gap=0.45, shadow=(6, 8, 14))

    # ---------- 5) 6 o'clock 12h world-time subdial ----------
    x, y = P6
    R = R6
    rr1 = R - 1.0
    rr0 = rr1 - 6.4
    ri = rr0 - 0.9

    def d6(dx, dy, d):
        c = mix((30, 12, 18), (106, 50, 58),
                clamp(0.5 - (dx * 0.55 + dy * 0.82) / (2 * ri) * 0.84, 0.0, 1.0))
        c = scalec(c, 0.93 + 0.11 * (math.sin(dx * 1.8 + 0.8 * math.sin(dy * 0.18)) * 0.5 + 0.5))
        c = scalec(c, 1.0 + 0.06 * math.sin(d * 2.2))
        if d > ri - 2.0:
            c = scalec(c, 0.55 + 0.45 * clamp((ri - d) / 2.0, 0.0, 1.0))
        return c

    sub_paint(cv, x, y, R, rr0, rr1, 0.9, d6)
    for k in range(12):
        if k % 6 == 0:
            continue
        sub_baton(cv, x, y, k * 30.0, 18.4, 24.8, 1.35)
    sf_text(cv, x, y - 19.8, "12", 6.6, 1.02, (242, 244, 248), gap=1.0, shadow=(6, 8, 12))
    sf_text(cv, x, y + 20.2, "6", 6.8, 1.04, (242, 244, 248), shadow=(6, 8, 12))

    # P / A (world-time AM/PM) in the gap between the 8 and 6 o'clock subdials
    sf_text(cv, 144.0, 210.0, "P", 5.2, 0.82, (214, 218, 225), shadow=(8, 10, 15))
    sf_text(cv, 154.0, 213.0, "A", 5.2, 0.82, (214, 218, 225), shadow=(8, 10, 15))

    # ---------- 6) hour markers: chunky red frame + white lume (3 / 8 restored) ----------
    mrg_marker(cv, 0.0, 78.0, 107.0, off=10.5, hw0=5.7, hw1=6.4)
    marks = [(30.0, 88.0, 111.0, 7.6, 8.4), (60.0, 87.0, 111.0, 7.6, 8.4), (90.0, 107.0, 116.0, 4.2, 4.6),
             (120.0, 90.0, 112.0, 6.4, 7.2), (150.0, 92.0, 113.0, 7.6, 8.4), (180.0, 94.0, 113.0, 7.8, 8.6),
             (210.0, 92.0, 113.0, 7.6, 8.4), (240.0, 96.0, 114.0, 7.2, 8.0), (270.0, 102.0, 114.0, 7.2, 8.0),
             (300.0, 86.0, 109.0, 7.6, 8.4), (330.0, 85.0, 109.0, 7.6, 8.4)]
    for (a, r0, r1, h0, h1) in marks:
        mrg_marker(cv, a, r0, r1, hw0=h0, hw1=h1)

    # ---------- 7a) 3 o'clock red-framed LCD (weekday / NYC / CHI) ----------
    lx, ly = PLCD
    HX, HY = 15.5, 18.5
    for y in range(int(ly - 22), int(ly + 23)):
        for x in range(int(lx - 19), int(lx + 20)):
            dx = x + 0.5 - lx
            dy = y + 0.5 - ly
            so = rrect_wh_sdf(dx, dy, HX, HY, 4.4)
            if so > 0.5:
                continue
            cov = clamp(0.5 - so, 0.0, 1.0)
            if so > -1.2:
                c = mix((44, 9, 13), (14, 3, 6), clamp(0.5 - (dx * 0.5 + dy * 0.86) / 30.0, 0, 1))
            else:
                sr = rrect_wh_sdf(dx, dy, HX - 1.2, HY - 1.2, 3.6)
                if sr > -0.45:
                    c = mix((26, 5, 8), (120, 16, 22), clamp(0.5 - (dx * 0.5 + dy * 0.86) / 30.0, 0, 1))
                elif sr > -2.6:
                    lt = clamp(0.5 - (dx * 0.5 + dy * 0.86) / 30.0, 0.0, 1.0)
                    c = mix((110, 12, 20), (224, 56, 54), lt)
                    if sr > -3.15:
                        c = mix(c, (250, 148, 126), 0.40 * lt)
                    elif sr < -3.6:
                        c = scalec(c, 0.72)
                else:
                    sl = rrect_wh_sdf(dx, dy, HX - 3.9, HY - 3.9, 2.6)
                    if sl > -0.62:
                        c = mix((150, 146, 140), (206, 202, 194),
                                clamp(0.5 - (dx * 0.5 + dy * 0.86) / 26.0, 0, 1))
                    else:
                        sw = rrect_wh_sdf(dx, dy, HX - 4.6, HY - 4.6, 2.2)
                        if sw < 0.35:
                            c = mix((7, 10, 9), (19, 26, 23), clamp((dy + 16.0) / 32.0, 0.0, 1.0))
                        else:
                            c = (10, 13, 12)
            cv.put(x, y, c, cov)
    for yy in (ly - 7.0, ly + 3.4):
        cv.capsule(lx - 8.2, yy, lx + 8.2, yy, 0.38, 0.38, (128, 142, 132), 0.80)
    wd = ["MON", "TUE", "WED", "THU", "FRI", "SAT", "SUN"][wday % 7] if valid else "---"
    sf_text(cv, lx, ly - 11.0, wd, 3.8, 0.44, (150, 176, 160), gap=0.9)
    sf_text(cv, lx, ly - 2.2, "NYC", 7.6, 0.92, (236, 246, 240), gap=0.9, shadow=(2, 4, 3))
    sf_text(cv, lx, ly + 8.6, "CHI", 7.6, 0.92, (236, 246, 240), gap=0.9, shadow=(2, 4, 3))

    # ---------- 7b) 4 o'clock diamond date window ----------
    dx0, dy0 = PDATE
    for y in range(int(dy0 - 18), int(dy0 + 19)):
        for x in range(int(dx0 - 18), int(dx0 + 19)):
            dx = x + 0.5 - dx0
            dy = y + 0.5 - dy0
            a = abs(dx) + abs(dy)
            if a > 16.0:
                continue
            cov = clamp(0.5 - (a - 15.6) * 0.70710678, 0.0, 1.0)
            if a > 12.8:
                e = (a - 12.8) / 2.8
                lt = clamp(0.5 - (dx * 0.55 + dy * 0.83) / 22.0, 0.0, 1.0)
                c = mix((46, 50, 58), (206, 210, 216), lt)
                c = scalec(c, 0.80 + 0.32 * math.sin(math.pi * e))
                if e > 0.86:
                    c = (30, 32, 38)
                elif e < 0.18:
                    c = scalec(c, 0.50)
            else:
                lt = clamp(0.5 - (dx + dy) / 26.0, 0.0, 1.0)
                c = mix((6, 7, 10), (30, 34, 41), lt * 0.75 + 0.25 * (1.0 - a / 12.8))
                gl = clamp(1.0 - abs((dx + dy) * 0.7 + 5.5) / 3.4, 0.0, 1.0)
                c = addc(c, 42 * gl * gl, 46 * gl * gl, 52 * gl * gl)
            cv.put(x, y, c, cov)
    if valid and 1 <= day <= 31:
        dtxt = f"{day}" if day < 10 else f"{day:02d}"
    else:
        dtxt = "--"
    if len(dtxt) == 1:
        sf_text(cv, dx0, dy0, dtxt, 12.2, 1.50, (242, 244, 247), shadow=(8, 10, 14))
    else:
        sf_text(cv, dx0, dy0, dtxt, 8.6, 1.06, (242, 244, 247), gap=0.5, shadow=(8, 10, 14))

    # ---------- 8) brand lettering ----------
    sf_text(cv, 231.0, 172.0, "MR-G", 11.4, 1.62, (212, 34, 42), gap=1.8,
            shadow=(52, 6, 10), hi=(250, 104, 88))
    sf_text(cv, 231.0, 187.5, "CASIO", 6.4, 0.90, (236, 239, 242), gap=1.5, shadow=(8, 8, 14))

    # ---------- 9) bezel: 4 Phillips screws, G-SHOCK / MR-G engravings ----------
    for ang in (32.0, 148.0, 212.0, 328.0):
        sx, sy = polar(ang, 145.5)
        screw(cv, sx, sy, ang)
    sf_arc(cv, "G-SHOCK", 0.0, 144.0, 12.6, 1.48, (176, 180, 186), gap=4.0,
           shadow=(18, 20, 24), hi=(218, 222, 226))
    sf_arc(cv, "MR-G", 180.0, 145.0, 12.6, 1.48, (176, 180, 186), gap=7.2, bottom=True,
           shadow=(18, 20, 24), hi=(218, 222, 226))

    # ---------- 10) crystal glare (very soft) ----------
    for y in range(0, H):
        dy = y + 0.5 - CY
        for x in range(0, W):
            dx = x + 0.5 - CX
            d = math.hypot(dx, dy)
            if d > MRG_CRY - 0.5:
                continue
            s = dx * 0.68 + dy * 0.73
            b1 = clamp(1.0 - abs(s + 42.0) / 40.0, 0.0, 1.0)
            b2 = clamp(1.0 - abs(s - 54.0) / 15.0, 0.0, 1.0)
            al = (0.055 * b1 * b1 + 0.028 * b2 * b2) * clamp(MRG_CRY - d, 0.0, 1.0)
            if al > 0.004:
                cv.put(x, y, (186, 202, 224), al)


def mrg_sword(cv, ang, back, tip, hw_base, hw_mid, lume_end, lw0, lw1, lume_start=7.0):
    """Faceted sword hand: u along the hand (0 = hub), v across it; lit from upper-left."""
    a = math.radians(ang)
    ux, uy = math.sin(a), -math.cos(a)
    vx, vy = math.cos(a), math.sin(a)
    lit_dot = vx * (-0.6) + vy * (-0.8)

    def hw(u):
        if u < -back or u > tip:
            return -1.0
        if u < 0.0:
            return 1.0 + (hw_base - 1.0) * clamp((u + back) / back, 0.0, 1.0)
        sh = tip * 0.60
        if u <= sh:
            return hw_base + (hw_mid - hw_base) * clamp(u / sh, 0.0, 1.0)
        return hw_mid * max(0.0, (tip - u) / (tip - sh)) ** 0.80

    def lw(u):
        if u < lume_start or u > lume_end:
            return 0.0
        t = clamp((u - lume_start) / (lume_end - lume_start), 0.0, 1.0)
        return lw0 + (lw1 - lw0) * t

    px0, py0 = CX + ux * (-back), CY + uy * (-back)
    px1, py1 = CX + ux * tip, CY + uy * tip
    m = max(hw_base, hw_mid) + 3.0
    x0 = int(min(px0, px1) - m)
    x1 = int(max(px0, px1) + m)
    y0 = int(min(py0, py1) - m)
    y1 = int(max(py0, py1) + m)
    # drop shadow (screen down-right, soft) for floating look
    for y in range(y0, y1 + 4):
        for x in range(x0, x1 + 4):
            px = x + 0.5 - 2.4 - CX
            py = y + 0.5 - 3.0 - CY
            u = px * ux + py * uy
            if u < -back - 1.0 or u > tip + 1.0:
                continue
            v = px * vx + py * vy
            w = hw(u)
            if w <= 0.0:
                continue
            s = w - abs(v) + 0.6
            if s > 0.0:
                cv.put(x, y, (3, 4, 8), min(1.0, s) * 0.55)
    for y in range(y0, y1 + 1):
        for x in range(x0, x1 + 1):
            px = x + 0.5 - CX
            py = y + 0.5 - CY
            u = px * ux + py * uy
            if u < -back - 0.5 or u > tip + 0.5:
                continue
            v = px * vx + py * vy
            w = hw(u)
            if w <= 0.0 or abs(v) > w + 0.9:
                continue
            cov = clamp(w - abs(v) + 0.5, 0.0, 1.0)
            fac = clamp(0.5 + 0.5 * (1.0 if v >= 0.0 else -1.0) * lit_dot, 0.0, 1.0)
            wl = lw(u)
            av = abs(v)
            if wl > 0.4 and av <= wl + 0.85:
                if av > wl - 0.40:
                    c = (58, 64, 76)                      # lume outline (dark seam)
                elif av > wl - 0.95:
                    c = (206, 212, 208)                   # lume edge
                else:
                    c = mix((238, 241, 236), (253, 254, 251), fac)
            else:
                c = mix((84, 90, 104), (245, 248, 252), fac * fac * (3.0 - 2.0 * fac))
                if w - av < 0.95:
                    c = mix(c, (252, 253, 255), 0.30 + 0.50 * fac)
            cv.put(x, y, c, cov)


def mrg_sec(cv, ang, back, tip):
    pb = polar(ang, -back)
    pt = polar(ang, tip)
    cv.capsule(pb[0] + 1.0, pb[1] + 1.3, pt[0] + 1.0, pt[1] + 1.3, 0.95, 0.42, (4, 6, 10), 0.50)
    cv.capsule(pb[0], pb[1], pt[0], pt[1], 0.90, 0.30, (214, 40, 44))
    a = math.radians(ang)
    ux, uy = math.sin(a), -math.cos(a)
    vx, vy = math.cos(a), math.sin(a)
    pc = polar(ang, -back * 0.55)
    pts = [(pc[0] + ux * 5.4, pc[1] + uy * 5.4), (pc[0] + vx * 2.7, pc[1] + vy * 2.7),
           (pc[0] - ux * 5.4, pc[1] - uy * 5.4), (pc[0] - vx * 2.7, pc[1] - vy * 2.7)]
    cv.poly(pts, (212, 38, 42))
    cv.capsule(pc[0] + ux * 4.2, pc[1] + uy * 4.2, pc[0] - ux * 4.2, pc[1] - uy * 4.2, 0.55, 0.55,
               (246, 112, 96), 0.80)
    cv.capsule(polar(ang, 4.0)[0], polar(ang, 4.0)[1], polar(ang, 40.0)[0], polar(ang, 40.0)[1],
               0.28, 0.20, (250, 150, 130), 0.70)


# ---------------- dynamic hands ----------------

def hand(cv, ang, back, tip, w0, w1, col, lume=None, lw=1.2, lstart=0.0, lend=0.0):
    # tail -> tip along ang
    tx, ty = polar(ang, -back)
    hx, hy = polar(ang, tip)
    cv.capsule(tx, ty, hx, hy, w0, w1, col, 1.0)
    if lume is not None:
        lx0, ly0 = polar(ang, lstart)
        lx1, ly1 = polar(ang, lend)
        cv.capsule(lx0, ly0, lx1, ly1, lw, lw, lume, 1.0)


def draw_hands(cv, style, hh, mm, ss, valid):
    if not valid:
        hh, mm, ss = 10, 10, 0
    ah = ((hh % 12) + mm / 60.0 + ss / 3600.0) * 30.0
    am = (mm + ss / 60.0) * 6.0
    asec = ss * 6.0
    lume = (207, 233, 214)
    if style == 0:
        steel, lsec = (214, 222, 221), (226, 244, 228)
        hand(cv, ah, 16.0, 78.0, 4.0, 2.5, steel, lume, 1.5, 8.0, 68.0)
        hand(cv, am, 18.0, 112.0, 3.0, 1.75, steel, lume, 1.2, 10.0, 102.0)
        hand(cv, asec, 24.0, 134.0, 0.8, 0.8, lsec)
        bx, by = polar(asec, 134.0)
        cv.disc(bx, by, 4.0, (236, 246, 232))
        cv.disc(CX, CY, 5.5, (192, 202, 200))
        cv.disc(CX, CY, 2.7, lume)
    elif style == 1:
        hcol, lume2, lsec = (16, 18, 20), (242, 242, 236), (224, 72, 46)
        hand(cv, ah, 16.0, 76.0, 3.5, 2.25, hcol, lume2, 1.25, 4.0, 66.0)
        hand(cv, am, 18.0, 110.0, 2.75, 1.6, hcol, lume2, 1.0, 2.0, 100.0)
        hand(cv, asec, 26.0, 132.0, 0.7, 0.7, lsec)
        cv.disc(CX, CY, 5.0, (18, 20, 22))
        cv.disc(CX, CY, 6.2, (170, 175, 175), 1.0)
        cv.disc(CX, CY, 5.0, (18, 20, 22))
        # subdial hands
        for (sx, sy, ang, back, tip) in [
            (114.0, 180.0, ss * 6.0, 6.0, 28.0),
            (180.0, 246.0, mm * 6.0 + ss * 0.1, 6.0, 26.0),
            (246.0, 180.0, ((hh + mm / 60.0) / 24.0) * 360.0, 5.0, 24.0),
        ]:
            a = math.radians(ang)
            dx, dy = math.sin(a), -math.cos(a)
            cv.capsule(sx - dx * back, sy - dy * back, sx + dx * tip, sy + dy * tip, 0.85, 0.85, (228, 226, 216))
            cv.disc(sx, sy, 2.4, (170, 174, 174))
            cv.disc(sx, sy, 1.2, (30, 32, 34))
    elif style == 2:
        steel, lume2, lsec = (217, 223, 225), (205, 224, 240), (245, 250, 252)
        hand(cv, ah, 16.0, 76.0, 3.5, 2.5, steel, lume2, 1.4, 6.0, 68.0)
        hand(cv, am, 18.0, 112.0, 2.75, 1.9, steel, lume2, 1.2, 4.0, 102.0)
        hand(cv, asec, 22.0, 132.0, 0.8, 0.8, lsec)
        cv.disc(CX, CY, 5.2, (200, 208, 212))
        cv.disc(CX, CY, 2.2, (120, 128, 132))
    elif style == 4:
        # MR-G: subdial hands first, then faceted sword hands with white lume, red seconds
        a24 = ((hh % 24) + mm / 60.0) / 24.0 * 360.0
        wh = (hh - 13) % 24  # world time = NYC (UTC-5) from local UTC+8
        awh = ((wh % 12) + (mm + ss / 60.0) / 60.0) * 30.0
        awm = (mm + ss / 60.0) * 6.0

        def subh(sx, sy, ang, back, tip, w0, w1, col):
            a2 = math.radians(ang)
            dx2, dy2 = math.sin(a2), -math.cos(a2)
            cv.capsule(sx - dx2 * back + 0.8, sy - dy2 * back + 1.1, sx + dx2 * tip + 0.8, sy + dy2 * tip + 1.1,
                       w0, w1, (4, 6, 10), 0.50)
            cv.capsule(sx - dx2 * back, sy - dy2 * back, sx + dx2 * tip, sy + dy2 * tip, w0, w1, col)

        subh(P24[0], P24[1], a24, 3.4, 15.0, 1.15, 0.42, (236, 239, 243))
        subh(PWT[0], PWT[1], awm, 3.4, 17.0, 0.95, 0.36, (232, 236, 240))
        subh(PWT[0], PWT[1], awh, 3.2, 11.0, 1.35, 0.50, (218, 44, 48))
        subh(P6[0], P6[1], awm, 3.4, 18.0, 1.05, 0.40, (234, 237, 241))
        subh(P6[0], P6[1], awh, 3.2, 11.5, 1.25, 0.48, (228, 208, 168))
        for (sx, sy) in (P24, PWT, P6):
            cv.disc(sx + 0.6, sy + 0.8, 2.9, (6, 8, 12), 0.60)
            cv.disc(sx, sy, 2.7, lambda dx, dy, d: mix((242, 245, 249), (110, 116, 126),
                                                       clamp(0.5 - (dx * 0.5 + dy * 0.8) / 5.4, 0.0, 1.0)))
            cv.disc(sx, sy, 1.1, (38, 42, 48))
        mrg_sword(cv, ah, 12.0, 47.0, 5.2, 6.0, 39.0, 2.35, 1.45, 8.0)
        mrg_sword(cv, am, 15.0, 86.0, 4.4, 5.0, 79.0, 1.95, 1.15, 9.5)
        mrg_sec(cv, asec, 22.0, 93.0)
        cv.disc(CX + 0.8, CY + 1.1, 8.4, (4, 5, 9), 0.55)
        cv.disc(CX, CY, 7.8, lambda dx, dy, d: mix((242, 245, 249), (104, 110, 120),
                                                   clamp(0.5 - (dx * 0.5 + dy * 0.8) / 15.6, 0.0, 1.0)))
        cv.ring(CX, CY, 5.0, 5.9, (44, 48, 56))
        cv.disc(CX, CY, 4.6, lambda dx, dy, d: mix((222, 226, 230), (130, 136, 146),
                                                   clamp(0.5 - (dx * 0.5 + dy * 0.8) / 9.2, 0.0, 1.0)))
        cv.disc(CX, CY, 1.8, (34, 38, 44))
    else:
        steel, lume2, lsec = (222, 228, 231), (204, 226, 244), (236, 240, 242)
        hand(cv, ah, 17.0, 78.0, 4.6, 4.6, steel, lume2, 2.0, 4.0, 66.0)
        hand(cv, am, 19.0, 112.0, 3.5, 3.5, steel, lume2, 1.5, 2.0, 100.0)
        hand(cv, asec, 22.0, 125.0, 0.75, 0.75, lsec)
        bx, by = polar(asec, -16.0)
        cv.disc(bx, by, 3.2, lsec)
        cv.disc(CX, CY, 5.6, (196, 204, 208))
        cv.disc(CX, CY, 2.2, (84, 90, 96))


BAKERS = [bake_emerald, bake_panda, bake_octagon, bake_oak, bake_mrg]


def render(style, hh=10, mm=9, ss=36, day=28, valid=True, wday=0):
    cv = Canvas()
    if style == 4:
        bake_mrg(cv, day, valid, wday)
    else:
        BAKERS[style](cv, day, valid)
    draw_hands(cv, style, hh, mm, ss, valid)
    return cv.im


def main():
    args = sys.argv[1:]
    hh, mm, ss = 10, 9, 36
    wday = 0
    if "--hh" in args:
        hh = int(args[args.index("--hh") + 1])
    if "--mm" in args:
        mm = int(args[args.index("--mm") + 1])
    if "--ss" in args:
        ss = int(args[args.index("--ss") + 1])
    if "--wday" in args:
        wday = int(args[args.index("--wday") + 1])
    os.makedirs(OUT_DIR, exist_ok=True)
    imgs = []
    for i, name in enumerate(STYLES):
        im = render(i, hh, mm, ss, wday=wday)
        p = os.path.join(OUT_DIR, f"clock_{name}.png")
        im.save(p)
        print("saved", p)
        imgs.append(im)
    # 3-col sheet with labels
    from PIL import ImageDraw
    cols = 3
    rows = (len(imgs) + cols - 1) // cols
    sheet = Image.new("RGB", (W * cols + 12 * (cols - 1), H * rows + 12 * (rows - 1)), (10, 12, 16))
    for i, im in enumerate(imgs):
        x = (i % cols) * (W + 12)
        y = (i // cols) * (H + 12)
        sheet.paste(im, (x, y))
        d = ImageDraw.Draw(sheet)
        d.text((x + 8, y + 6), STYLES[i], fill=(230, 230, 230))
    sp = os.path.join(OUT_DIR, "clock_sheet.png")
    sheet.save(sp)
    print("saved", sp)


if __name__ == "__main__":
    main()
