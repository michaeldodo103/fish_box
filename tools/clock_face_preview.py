#!/usr/bin/env python3
"""M3.14 clock face offline preview (mirrors components/tank_scene/clock_face.c).

Renders the four de-identified watch styles at 360x360 for visual tuning before
porting parameters to C. Output goes to art_src/preview/ (not tracked).

Usage:
    py -3 tools/clock_face_preview.py                 # 4 faces + 2x2 sheet at 10:09:36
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

STYLES = ["emerald_diver", "panda_chrono", "octagon_sport", "oak_digital"]
NAMES = ["翡翠潜水", "熊猫计时", "八角运动", "橡树数显"]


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
    else:
        steel, lume2, lsec = (222, 228, 231), (204, 226, 244), (236, 240, 242)
        hand(cv, ah, 17.0, 78.0, 4.6, 4.6, steel, lume2, 2.0, 4.0, 66.0)
        hand(cv, am, 19.0, 112.0, 3.5, 3.5, steel, lume2, 1.5, 2.0, 100.0)
        hand(cv, asec, 22.0, 125.0, 0.75, 0.75, lsec)
        bx, by = polar(asec, -16.0)
        cv.disc(bx, by, 3.2, lsec)
        cv.disc(CX, CY, 5.6, (196, 204, 208))
        cv.disc(CX, CY, 2.2, (84, 90, 96))


BAKERS = [bake_emerald, bake_panda, bake_octagon, bake_oak]


def render(style, hh=10, mm=9, ss=36, day=28, valid=True):
    cv = Canvas()
    BAKERS[style](cv, day, valid)
    draw_hands(cv, style, hh, mm, ss, valid)
    return cv.im


def main():
    args = sys.argv[1:]
    hh, mm, ss = 10, 9, 36
    if "--hh" in args:
        hh = int(args[args.index("--hh") + 1])
    if "--mm" in args:
        mm = int(args[args.index("--mm") + 1])
    if "--ss" in args:
        ss = int(args[args.index("--ss") + 1])
    os.makedirs(OUT_DIR, exist_ok=True)
    imgs = []
    for i, name in enumerate(STYLES):
        im = render(i, hh, mm, ss)
        p = os.path.join(OUT_DIR, f"clock_{name}.png")
        im.save(p)
        print("saved", p)
        imgs.append(im)
    # 2x2 sheet with labels
    from PIL import ImageDraw
    sheet = Image.new("RGB", (W * 2 + 12, H * 2 + 12), (10, 12, 16))
    for i, im in enumerate(imgs):
        x = (i % 2) * (W + 12)
        y = (i // 2) * (H + 12)
        sheet.paste(im, (x, y))
        d = ImageDraw.Draw(sheet)
        d.text((x + 8, y + 6), STYLES[i], fill=(230, 230, 230))
    sp = os.path.join(OUT_DIR, "clock_sheet.png")
    sheet.save(sp)
    print("saved", sp)


if __name__ == "__main__":
    main()
