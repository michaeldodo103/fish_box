"""离线预览 fish.c 的新绘制算法（精灵生成 + 脊柱行波 + 俯仰 + 掉头压扁 + 远近缩放）。
只用于开发期目视核对与调参；C 端是同一套公式，参数改这里仅供预览。
usage: python tools/fish_preview.py
"""
import math, os
from PIL import Image, ImageDraw

TS_PI = 3.14159265


def rgb565(c):
    r = ((c >> 11) & 0x1F) * 255 // 31
    g = ((c >> 5) & 0x3F) * 255 // 63
    b = (c & 0x1F) * 255 // 31
    return (r, g, b)


def dim(c, b):
    if b >= 256:
        return c
    if b < 8:
        b = 8
    r = (((c >> 11) & 0x1F) * b >> 8)
    g = (((c >> 5) & 0x3F) * b >> 8)
    bl = ((c & 0x1F) * b >> 8)
    return (r << 11) | (g << 5) | bl


def ts_rgb(r, g, b):
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)


def sin_n(a):
    a -= 2 * math.pi * math.floor(a / (2 * math.pi))
    return math.sin(a)


def blend565(d, s, a):
    """与 C 端 fish_blend 一致：a=0..256 的 RGB565 线性混合"""
    if a >= 256:
        return s
    dr, dg, db = (d >> 11) & 31, (d >> 5) & 63, d & 31
    sr, sg, sb = (s >> 11) & 31, (s >> 5) & 63, s & 31
    r = dr + (((sr - dr) * a) >> 8)
    g = dg + (((sg - dg) * a) >> 8)
    b = db + (((sb - db) * a) >> 8)
    return (r << 11) | (g << 5) | b


# 水母伞盖几何（与 fish.c 一致）
J_CY, J_RX, J_RY, J_RIM, J_HWB = 0.22, 0.42, 0.21, 1.10, 0.26
# 触须表：u（伞缘位置）、长度占可用垂长比例、摆幅（局部像素）、相位、是否口腕
J_TENTS = [
    (-0.30, 0.56, 1.5, 0.0, 1),
    (0.02, 0.68, 1.7, 0.6, 1),
    (0.32, 0.50, 1.4, 1.2, 1),
    (-0.88, 0.86, 2.3, 1.9, 0),
    (-0.64, 0.70, 2.1, 2.6, 0),
    (-0.44, 0.80, 2.4, 3.3, 0),
    (0.44, 0.74, 2.2, 4.0, 0),
    (0.64, 0.92, 2.5, 4.7, 0),
    (0.88, 0.78, 2.2, 5.4, 0),
]


class Fish:
    pass


def add_fin(f, cx, cy, a, b, ua, ub, hmax, col, edge, top):
    w, h = f.w, f.h
    for x in range(w):
        u0 = (x - cx) / a
        if u0 <= ua or u0 >= ub or u0 <= -0.97 or u0 >= 0.97:
            continue
        q = (u0 - ua) / (ub - ua)
        bell = math.sin(TS_PI * q)
        if bell <= 0.06:
            continue
        surf = b * math.sqrt(1.0 - u0 * u0)
        hh = hmax * bell
        if top:
            ya = round(cy - surf - hh); yb = round(cy - surf) - 1; yedge = cy - surf - hh
        else:
            ya = round(cy + surf) + 1; yb = round(cy + surf + hh); yedge = cy + surf + hh
        ya = max(ya, 0); yb = min(yb, h - 1)
        for y in range(ya, yb + 1):
            if f.spr[y][x]:
                continue
            c = col
            if abs(y - yedge) < 1.3:
                c = edge
            elif (x & 3) == 1:
                c = dim(col, 228)
            f.spr[y][x] = c


def add_pectoral(f, ex, ey, rx, ry, tilt, col, edge):
    ct, st = math.cos(tilt), math.sin(tilt)
    for y in range(f.h):
        for x in range(f.w):
            if not f.spr[y][x]:
                continue
            dx, dy = x - ex, y - ey
            u = (dx * ct + dy * st) / rx
            v = (-dx * st + dy * ct) / ry
            e = u * u + v * v
            if e <= 1.0:
                f.spr[y][x] = edge if e > 0.70 else col


def koi_body_color(f, u, v):
    c = f.body
    if f.pat == 'gold':
        if v > 0.40: c = f.belly
        elif v < -0.35: c = dim(f.body, 215)
    elif f.pat == 'ink':
        c = f.belly if v > 0.42 else f.body
        if v < -0.45: c = dim(c, 200)
        du, dv = (u + 0.15) / 0.30, (v + 0.10) / 0.45
        if v < 0.25 and du * du + dv * dv < 1.0: c = f.patch
    elif f.pat == 'bekko':
        c = f.belly if v > 0.46 else f.body
        d1, e1 = (u + 0.48) / 0.30, (v - 0.02) / 0.55
        d2, e2 = (u - 0.02) / 0.24, (v + 0.10) / 0.46
        d3, e3 = (u - 0.28) / 0.22, (v - 0.22) / 0.38
        if v < 0.40 and (d1 * d1 + e1 * e1 < 1 or d2 * d2 + e2 * e2 < 1 or d3 * d3 + e3 * e3 < 1):
            c = f.patch
            if v < -0.35: c = dim(c, 232)
        elif v < -0.42:
            c = dim(c, 225)
    elif f.pat == 'tancho':
        c = f.belly if v > 0.45 else f.body
        du, dv = (u - 0.48) / 0.28, (v + 0.58) / 0.38
        if v < -0.10 and du * du + dv * dv < 1.0: c = f.patch
        elif v < -0.42: c = dim(c, 225)
    else:
        c = f.belly if v > 0.48 else f.body
        d1, e1 = (u + 0.30) / 0.40, (v + 0.18) / 0.62
        d2, e2 = (u - 0.48) / 0.28, (v + 0.10) / 0.52
        d3, e3 = (u + 0.78) / 0.20, (v - 0.05) / 0.40
        if v < 0.42 and (d1 * d1 + e1 * e1 < 1 or d2 * d2 + e2 * e2 < 1 or d3 * d3 + e3 * e3 < 1):
            c = f.patch
            if v < -0.35: c = dim(c, 220)
        elif v < -0.42: c = dim(c, 225)
    return c


def oval_body_color(f, u, v):
    c = f.body
    if f.pat == 'clown':
        c = f.belly if v > 0.32 else f.body
        if v < -0.50: c = dim(f.body, 215)
        for bu in (-0.45, -0.04, 0.27):
            d = abs(u - bu)
            if d < 0.10: c = f.patch; break
            if d < 0.155: c = 0x10A2; break
    elif f.pat == 'tang':
        c = f.belly if v > 0.36 else f.body
        if v < -0.52: c = dim(f.body, 200)
        du, dv = (u + 0.10) / 0.52, (v + 0.16) / 0.40
        if du * du + dv * dv < 1.0: c = f.patch
    elif f.pat == 'snapper':
        c = f.belly if v > 0.46 else f.body
        if v < -0.40: c = dim(f.body, 215)
        if abs(v - 0.02) < 0.15 and u > -0.35: c = f.patch
    elif f.pat == 'lion':
        c = f.belly if v > 0.40 else f.body
        if v < -0.46: c = dim(f.body, 210)
        su = (u + 1.0) * 2.6
        fr = su - math.floor(su)
        if v < 0.36 and fr < 0.34:
            c = f.patch if (0.12 < fr < 0.24) else f.fin
    elif f.pat == 'lump':
        c = f.belly if v > 0.48 else (dim(f.belly, 228) if v > 0.30 else f.body)
        if v < -0.46: c = dim(f.body, 200)
        hx = int((u + 1.2) * 5.0); hy = int((v + 1.2) * 4.0)
        h = ((hx + 2) * 73856093 ^ (hy + 9) * 19349663) & 0xFFFFFFFF
        h = (h ^ (h >> 13)) & 0xFFFFFFFF; h = (h * 1274126177) & 0xFFFFFFFF; h ^= h >> 16
        if v < 0.42 and (h & 3) == 0: c = f.patch
    elif f.pat == 'flat':
        c = f.body
        if v < -0.50: c = dim(f.body, 185)
        elif v > 0.58: c = f.belly
        hx = int((u + 1.2) * 6.0); hy = int((v + 1.2) * 3.0)
        h = ((hx + 7) * 73856093 ^ (hy + 1) * 19349663) & 0xFFFFFFFF
        h = (h ^ (h >> 13)) & 0xFFFFFFFF; h = (h * 1274126177) & 0xFFFFFFFF; h ^= h >> 16
        if v < 0.52 and (h & 3) == 0: c = f.patch
        elif v < -0.05 and (h & 7) == 1: c = dim(f.body, 200)
    else:
        c = f.belly if v > 0.36 else f.body
    return c


def slim_body_color(f, u, v):
    c = f.body
    if f.pat == 'speckle':
        c = f.belly if v > 0.34 else f.body
        if v < -0.42: c = dim(f.body, 205)
        if abs(v - 0.06) < 0.10: c = dim(f.belly, 235)
        hx = int((u + 1.2) * 11.0); hy = int((v + 1.2) * 7.0)
        h = (hx * 73856093 ^ hy * 19349663) & 0xFFFFFFFF
        h = (h ^ (h >> 13)) & 0xFFFFFFFF; h = (h * 1274126177) & 0xFFFFFFFF; h ^= h >> 16
        if v < 0.25 and (h & 7) == 0: c = f.patch
    elif f.pat == 'char':
        c = f.belly if v > 0.38 else f.body
        if 0.18 < v <= 0.38: c = dim(f.belly, 224)
        if v < -0.40: c = dim(f.body, 185)
        hx = int((u + 1.2) * 11.0); hy = int((v + 1.2) * 8.0)
        h = ((hx + 3) * 73856093 ^ hy * 19349663) & 0xFFFFFFFF
        h = (h ^ (h >> 13)) & 0xFFFFFFFF; h = (h * 1274126177) & 0xFFFFFFFF; h ^= h >> 16
        if v < 0.24 and (h & 7) == 0: c = f.patch
        elif v < 0.10 and (h & 31) == 5: c = dim(f.belly, 232)
    elif f.pat == 'capelin':
        c = f.belly if v > 0.34 else f.body
        if v < -0.40: c = dim(f.body, 190)
        if -0.12 < v < 0.26:
            hx = int((u + 1.2) * 13.0)
            hh = (hx * 73856093 ^ 7 * 19349663) & 0xFFFFFFFF
            hh = (hh ^ (hh >> 13)) & 0xFFFFFFFF; hh = (hh * 1274126177) & 0xFFFFFFFF; hh ^= hh >> 16
            c = f.belly if (hh & 3) == 0 else f.patch
    elif f.pat == 'barracuda':
        c = f.belly if v > 0.34 else f.body
        if v < -0.42: c = dim(f.body, 185)
        elif -0.10 < v <= 0.34: c = f.patch
        if v < 0.22 and -0.62 < u < 0.46:
            bar = (u + 0.62) * 4.2
            if bar - math.floor(bar) < 0.24:
                c = dim(c, 205) if v > 0.12 else dim(f.body, 170)
    elif f.pat == 'medaka':
        c = f.belly if v > 0.22 else f.body
        if v < -0.40: c = dim(f.body, 210)
        if abs(v - 0.12) < 0.10: c = f.patch
    else:
        c = f.belly if v > 0.34 else f.body
    return c


def spindle_body_color(f, u, v, e):
    c = f.body
    if f.pat == 'barb':
        c = f.belly if v > 0.32 else f.body
        if v < -0.42: c = dim(f.body, 205)
        if v < 0.34:
            for bu in (-0.62, -0.26, 0.10, 0.44):
                if abs(u - bu) < 0.085:
                    c = f.patch; break
        if e > 0.86: c = dim(c, 200)
    elif f.pat == 'neon':
        c = f.body
        if v < -0.44: c = dim(f.body, 190)
        elif -0.34 < v < 0.10: c = f.fin
        elif v >= 0.10: c = f.patch if u > -0.05 else f.belly
        if e > 0.86: c = dim(c, 200)
    else:
        c = f.body
        if v < -0.28: c = dim(f.body, 176)
        elif v > 0.30: c = f.belly
        if e > 0.80: c = dim(f.body, 140)
    return c


def make_sprite(shape, pat, w, h, body, belly, fin, patch):
    f = Fish()
    f.w, f.h, f.shape, f.pat = w, h, shape, pat
    f.body, f.belly, f.fin, f.patch = body, belly, fin, patch
    f.spr = [[0] * w for _ in range(h)]
    cx = cy = a = b = 0.0
    if shape == 'koi':
        cx, cy, a, b = w * 0.58, h * 0.5, w * 0.34, h * 0.32
        tx0 = cx - a * 0.78
        for y in range(h):
            for x in range(w):
                dx, dy = x - cx, y - cy
                u, v = dx / a, dy / b
                e = u * u + v * v
                c = 0
                if e <= 1.0:
                    c = koi_body_color(f, u, v)
                    if e > 0.86: c = dim(c, 140)
                elif x <= int(tx0):
                    t = (tx0 - x) / (tx0 if tx0 > 0.5 else 0.5)
                    half = (0.06 + 0.46 * t) * h
                    notch = (t - 0.45) * 0.58 * h if t > 0.45 else 0.0
                    if abs(dy) <= half and abs(dy) >= notch:
                        c = dim(fin, 230) if t > 0.55 else fin
                f.spr[y][x] = c
        add_fin(f, cx, cy, a, b, -0.62, 0.20, h * 0.16, fin, dim(fin, 200), True)
        add_fin(f, cx, cy, a, b, -0.60, -0.14, h * 0.11, fin, dim(fin, 205), False)
        add_pectoral(f, cx + a * 0.08, cy + b * 0.40, a * 0.22, b * 0.44, 0.35, dim(fin, 236), dim(fin, 196))
        ex, ey = int(cx + a * 0.62), int(cy - b * 0.16)
        f.spr[ey][ex] = 0xFFFF; f.spr[ey][ex + 1] = 0xF7BE
        f.spr[ey + 1][ex] = 0x10A2; f.spr[ey + 1][ex + 1] = 0x10A2
        f.cx, f.cy = w * 0.58, h * 0.5
    elif shape == 'spindle':
        cx, cy, a, b = w * 0.56, h * 0.5, w * 0.31, h * 0.36
        tx0 = cx - a * 0.72
        for y in range(h):
            for x in range(w):
                dx, dy = x - cx, y - cy
                u, v = dx / a, dy / b
                e = u * u + v * v
                c = 0
                if e <= 1.0:
                    c = spindle_body_color(f, u, v, e)
                elif x <= int(tx0):
                    t = (tx0 - x) / (tx0 if tx0 > 0.5 else 0.5)
                    half = (0.07 + 0.36 * t) * h
                    notch = (t - 0.50) * 0.62 * h if t > 0.50 else 0.0
                    if abs(dy) <= half and abs(dy) >= notch:
                        c = dim(fin, 225) if t > 0.62 else fin
                f.spr[y][x] = c
        add_fin(f, cx, cy, a, b, -0.55, 0.16, h * 0.15, fin, dim(fin, 195), True)
        add_fin(f, cx, cy, a, b, -0.52, -0.14, h * 0.10, fin, dim(fin, 200), False)
        add_pectoral(f, cx + a * 0.06, cy + b * 0.40, a * 0.20, b * 0.42, 0.35, dim(fin, 238), dim(fin, 198))
        ex, ey = int(cx + a * 0.46), int(cy - b * 0.26)
        f.spr[ey][ex] = 0xFFFF; f.spr[ey][ex + 1] = 0xFFFF
        f.spr[ey + 1][ex] = 0xFFFF; f.spr[ey + 1][ex + 1] = 0x0841; f.spr[ey + 1][ex + 2] = 0x0841
        f.cx, f.cy = w * 0.56, h * 0.5
    elif shape == 'oval':
        cx, cy, a, b = w * 0.56, h * 0.5, w * 0.33, h * 0.37
        tx0 = cx - a * 0.70
        for y in range(h):
            for x in range(w):
                dx, dy = x - cx, y - cy
                u, v = dx / a, dy / b
                e = u * u + v * v
                c = 0
                if e <= 1.0:
                    c = oval_body_color(f, u, v)
                    if e > 0.84: c = dim(c, 160)
                elif x <= int(tx0):
                    t = (tx0 - x) / (tx0 if tx0 > 0.5 else 0.5)
                    half = (0.10 + 0.36 * t) * h
                    if abs(dy) <= half:
                        c = dim(fin, 220) if t > 0.68 else fin
                f.spr[y][x] = c
        add_fin(f, cx, cy, a, b, -0.52, 0.28, h * 0.13, fin, dim(fin, 175), True)
        add_fin(f, cx, cy, a, b, -0.50, -0.10, h * 0.09, fin, dim(fin, 185), False)
        add_pectoral(f, cx + a * 0.05, cy + b * 0.36, a * 0.19, b * 0.36, 0.35, dim(fin, 235), dim(fin, 190))
        ex, ey = int(cx + a * 0.56), int(cy - b * 0.18)
        f.spr[ey][ex] = 0xFFFF; f.spr[ey][ex + 1] = 0xF7BE
        f.spr[ey + 1][ex] = 0x10A2; f.spr[ey + 1][ex + 1] = 0x10A2
        f.cx, f.cy = w * 0.56, h * 0.5
    elif shape == 'slim':
        cx, cy, a, b = w * 0.57, h * 0.5, w * 0.34, h * 0.30
        tx0 = cx - a * 0.80
        for y in range(h):
            for x in range(w):
                dx, dy = x - cx, y - cy
                u, v = dx / a, dy / b
                e = u * u + v * v
                c = 0
                if e <= 1.0:
                    c = slim_body_color(f, u, v)
                    if e > 0.84: c = dim(c, 155)
                elif x <= int(tx0):
                    t = (tx0 - x) / (tx0 if tx0 > 0.5 else 0.5)
                    half = (0.07 + 0.34 * t) * h
                    notch = (t - 0.55) * 0.42 * h if t > 0.55 else 0.0
                    if abs(dy) <= half and abs(dy) >= notch:
                        c = dim(fin, 225) if t > 0.62 else fin
                f.spr[y][x] = c
        add_fin(f, cx, cy, a, b, -0.42, 0.10, h * 0.18, fin, dim(fin, 205), True)
        add_fin(f, cx, cy, a, b, -0.55, -0.18, h * 0.12, fin, dim(fin, 205), False)
        add_pectoral(f, cx + a * 0.12, cy + b * 0.40, a * 0.13, b * 0.34, 0.35, dim(fin, 236), dim(fin, 196))
        ex, ey = int(cx + a * 0.60), int(cy - b * 0.14)
        if h <= 10:
            f.spr[ey][ex] = 0xF7BE; f.spr[ey][ex + 1] = 0x10A2; f.spr[ey + 1][ex] = 0x10A2
        else:
            f.spr[ey][ex] = 0xFFFF; f.spr[ey][ex + 1] = 0xF7BE
            f.spr[ey + 1][ex] = 0x10A2; f.spr[ey + 1][ex + 1] = 0x10A2
        f.cx, f.cy = w * 0.57, h * 0.5
    elif shape == 'jelly':
        # 只有伞盖 + 连续扇贝形伞缘；触须由 draw_jelly 实时画（锚在伞缘上）
        cx, cy = w * 0.5, h * J_CY
        f.cx, f.cy = cx, cy
        rx, ry = w * J_RX, h * J_RY
        rim_y = cy + ry * J_RIM
        rim_hw = rx * (1 - J_HWB * J_RIM * J_RIM)
        edge_top, edge_low = dim(body, 150), dim(belly, 180)
        fringe_max = ry * 0.48
        for y in range(h):
            for x in range(w):
                c = 0
                dx = x - cx
                t = (y - cy) / ry
                if t <= J_RIM:
                    if t <= 0:
                        q = 1 - t * t
                        hw = rx * math.sqrt(q) if q > 0 else 0.0
                    else:
                        hw = rx * (1 - J_HWB * t * t)
                    if abs(dx) <= hw:
                        c = body
                        if t > 0.62:
                            a = int((t - 0.62) / 0.48 * 256)
                            c = blend565(body, belly, max(0, min(256, a)))
                        hu = (dx + rx * 0.30) / (rx * 0.32)
                        hv = (y - (cy - ry * 0.45)) / (ry * 0.25)
                        he = hu * hu + hv * hv
                        if he < 1.0:
                            c = patch if he < 0.45 else blend565(c, patch, 120)
                        if hw - abs(dx) < 1.0 or y - (cy - ry) < 1.0:
                            c = edge_low if t > 0.30 else edge_top
                elif y <= rim_y + fringe_max + 1:
                    u = dx / rim_hw
                    if abs(u) <= 1.0:
                        sc = abs(sin_n(math.pi * 2.5 * u))
                        taper = 0.35 + 0.65 * math.sqrt(1 - u * u)
                        depth = ry * (0.06 + 0.42 * sc) * taper
                        if y - rim_y <= depth:
                            c = belly if sc > 0.55 else dim(belly, 220)
                f.spr[y][x] = c
    return f


MOT = {
    'spindle': (4.4, 0.24, 1.85, 0.55, 0.30),
    'koi': (4.2, 0.26, 1.15, 0.50, 0.55),
    'oval': (4.6, 0.22, 2.20, 0.55, 0.28),
    'slim': (4.8, 0.22, 2.70, 0.55, 0.24),
    'jelly': (0, 0, 0, 0, 0.30),
}


def mix8(d, s, a):
    return (d[0] + (((s[0] - d[0]) * a) >> 8),
            d[1] + (((s[1] - d[1]) * a) >> 8),
            d[2] + (((s[2] - d[2]) * a) >> 8))


def shade565(c, fog, fq, bright=100):
    """与 fish.c fish_shade 一致：远鱼向雾色混合 + 远暗近亮（565 域）。"""
    r = (c >> 11) & 31
    g = (c >> 5) & 63
    b = c & 31
    fr = (fog >> 11) & 31
    fg = (fog >> 5) & 63
    fb = fog & 31
    r = ((r * (256 - fq) + fr * fq) * bright) >> 16
    g = ((g * (256 - fq) + fg * fq) * bright) >> 16
    b = ((b * (256 - fq) + fb * fq) * bright) >> 16
    return (r << 11) | (g << 5) | b


def draw_jelly(img, f, x, y, s=1.0, phase=0.0, b256=256, vx=0.0, fog=None, fog_fq=0, bright=100):
    """水母：先画锚在伞缘上的口腕/触须，再画伞盖精灵（根部被伞盖遮住）。公式与 fish.c 一致。"""
    w, h = f.w, f.h
    pl = sin_n(phase)
    sx = s * (1.0 + 0.085 * pl)
    sy = s * (1.0 - 0.060 * pl)
    Cx, Cy = x, y
    rx, ry = w * J_RX, h * J_RY
    fcx, fcy = f.cx, f.cy
    rim_y = fcy + ry * J_RIM
    rim_hw = rx * (1 - J_HWB * J_RIM * J_RIM)
    avail = ((h - 1) - rim_y) * 1.35  # 触须可垂到精灵框下方（实时绘制不受框限制）
    zf = max(0, min(100, int((s - 0.82) * 416.0)))
    b_eff = b256 * (84 + zf * 16 // 100) // 100
    pix = img.load()
    IW, IH = img.size
    lean = max(-1.8, min(1.8, -vx * 0.06))

    # 1) 触须（细，蓝白）与口腕（粗 2px，粉白）
    for (u, lf, amp, ph, thick) in J_TENTS:
        len_s = lf * avail * sy
        if len_s < 2.0:
            continue
        rls_x = Cx + (u * rim_hw) * sx
        rls_y = Cy + ((rim_y - 1.0) - fcy) * sy
        y0 = int(round(rls_y))
        y1 = int(math.floor(rls_y + len_s))
        wph = phase * 1.5 + ph
        base_c = f.belly if thick else f.fin
        col = rgb565(shade565(base_c, fog, fog_fq, bright) if fog is not None else dim(base_c, b_eff))
        a_amp = amp * (0.70 if thick else 1.0) * sx
        for py in range(max(0, y0), min(IH - 1, y1) + 1):
            tt = (py - rls_y) / len_s
            tt = 0.0 if tt < 0 else (1.0 if tt > 1 else tt)
            sway = a_amp * tt * math.sqrt(tt) * sin_n(wph - 3.2 * tt)
            xi = int(round(rls_x + sway + lean * tt * tt))
            a = int((235 - 70 * tt) if thick else (210 - 65 * tt))
            if 0 <= xi < IW:
                pix[xi, py] = mix8(pix[xi, py], col, a)
            if thick and 0 <= xi + 1 < IW:
                taper = max(0.0, 1.0 - max(0.0, tt - 0.60) / 0.35)
                if taper > 0.02:
                    pix[xi + 1, py] = mix8(pix[xi + 1, py], col, int(a * 0.62 * taper))

    # 2) 伞盖精灵（无横向剪切，随脉动缩放）
    hw = (w * 0.5 + 4.6) * sx + 2.0
    up = fcy * sy + 3.0
    dn = ((h - 1) - fcy) * sy + 0.36 * (h - 1 - (fcy + h * J_RY * J_RIM)) * sy + 5.0
    xa = max(0, int(Cx - hw)); xb = min(IW - 1, int(Cx + hw) + 1)
    ya = max(0, int(Cy - up)); yb = min(IH - 1, int(Cy + dn) + 1)
    for py in range(ya, yb + 1):
        ly = (py - Cy) / sy
        row = int(math.floor(fcy + ly + 0.5))
        if row < 0 or row >= h:
            continue
        for pxi in range(xa, xb + 1):
            col = int(math.floor(fcx + (pxi - Cx) / sx + 0.5))
            if col < 0 or col >= w:
                continue
            c = f.spr[row][col]
            if c:
                pix[pxi, py] = rgb565(shade565(c, fog, fog_fq, bright) if fog is not None else dim(c, b_eff))
    return (xa, ya, xb, yb)


def draw_fish(img, f, x, y, scale=1.0, pitch=0.0, phase=0.0, thrust=0.8, turn_pr=None,
              turn_from=1, facing=1, b256=256, vx=0.0, fog=None, fog_fq=0, bright=100):
    """把鱼画到 PIL Image（RGBA 直接 setpixel），返回 bbox。公式与 fish.c 对齐。"""
    if f.shape == 'jelly':
        return draw_jelly(img, f, x, y, scale, phase, b256, vx, fog=fog, fog_fq=fog_fq, bright=bright)
    w, h = f.w, f.h
    squash = 1.0
    if turn_pr is not None:
        facing = turn_from if turn_pr < 0.5 else facing
        squash = max(abs(math.cos(TS_PI * turn_pr)), 0.05)
    bk, bamp, _, pmax, _ = MOT[f.shape]
    s = scale
    cp, sp = math.cos(pitch), math.sin(pitch)
    hx, hy = facing * cp, sp
    dxn, dyn = -facing * sp, cp
    Cx, Cy = x, y
    amp = h * bamp * (0.55 + 0.50 * thrust)
    bend = []
    for c in range(w):
        u = (w - 1 - c) / (w - 1)
        wgt = u * u * (0.40 + 0.60 * u)
        bend.append(amp * wgt * sin_n(phase - bk * u))
    ex = max(f.cx, w - f.cx) * s * squash + 2.5
    ey = max(f.cy, h - f.cy) * s + amp * s + 2.5
    hw = abs(hx) * ex + abs(dxn) * ey
    hh = abs(hy) * ex + abs(dyn) * ey
    pix = img.load()
    for py in range(int(math.floor(y - hh)), int(math.ceil(y + hh)) + 1):
        if py < 0 or py >= img.size[1]:
            continue
        dy = py - y
        for pxi in range(int(math.floor(x - hw)), int(math.ceil(x + hw)) + 1):
            if pxi < 0 or pxi >= img.size[0]:
                continue
            dx = pxi - x
            lx = (dx * hx + dy * hy) / (s * squash)
            ly = (dx * dxn + dy * dyn) / s
            col = math.floor(f.cx + lx)
            if col < 0 or col >= w:
                continue
            row = math.floor(f.cy + ly - bend[col])
            if row < 0 or row >= h:
                continue
            c = f.spr[row][col]
            if not c:
                continue
            # 预乘一点 alpha 让预览更接近屏上观感
            pix[pxi, py] = rgb565(shade565(c, fog, fog_fq, bright) if fog is not None else c)
    return (x - hw, y - hh, x + hw, y + hh)


def gradient_bg(w, h, top, bot):
    img = Image.new('RGB', (w, h))
    pix = img.load()
    for y in range(h):
        t = y / max(1, h - 1)
        c = tuple(int(top[i] * (1 - t) + bot[i] * t) for i in range(3))
        for x in range(w):
            pix[x, y] = c
    return img


SPECS = [
    ('tropical 橙红(纺锤)', 'spindle', 'plain', 42, 22, 0xF9A2, 0xFE8C, 0xF2C3, 0),
    ('chinese 红白(锦鲤)', 'koi', 'kohacu', 58, 23, 0xFFFF, 0xF7BE, 0xFB8E, 0xF9E2),
    ('chinese 丹顶(锦鲤)', 'koi', 'tancho', 50, 20, 0xFFFF, 0xF7BE, 0xFB8E, 0xF800),
    ('caribbean 小丑(圆身)', 'oval', 'clown', 32, 18, ts_rgb(255, 122, 16), ts_rgb(255, 170, 70), ts_rgb(255, 150, 40), 0xFFFF),
    ('caribbean 蓝吊(圆身)', 'oval', 'tang', 38, 20, ts_rgb(20, 92, 220), ts_rgb(90, 160, 245), ts_rgb(255, 220, 50), ts_rgb(10, 20, 60)),
    ('arctic 红点鲑(细长)', 'slim', 'char', 44, 17, ts_rgb(58, 88, 84), ts_rgb(250, 204, 172), ts_rgb(240, 118, 56), ts_rgb(250, 112, 48)),
    ('arctic 水母', 'jelly', 'jelly', 26, 38, ts_rgb(200, 238, 250), ts_rgb(246, 200, 232), ts_rgb(186, 222, 244), 0xFFFF),
    ('arctic 北极鳕', 'slim', 'speckle', 48, 17, ts_rgb(148, 136, 110), ts_rgb(234, 228, 210), ts_rgb(120, 110, 88), ts_rgb(86, 76, 56)),
    ('arctic 毛鳞鱼', 'slim', 'capelin', 24, 9, ts_rgb(96, 140, 170), ts_rgb(240, 247, 250), ts_rgb(186, 214, 228), ts_rgb(232, 244, 250)),
    ('arctic 圆鳍鱼', 'oval', 'lump', 36, 26, ts_rgb(88, 118, 150), ts_rgb(204, 222, 236), ts_rgb(132, 158, 184), ts_rgb(48, 64, 92)),
    ('arctic 格陵兰鲽', 'oval', 'flat', 46, 18, ts_rgb(92, 86, 82), ts_rgb(198, 200, 202), ts_rgb(72, 70, 72), ts_rgb(150, 148, 142)),
    ('tropical 虎皮鱼', 'spindle', 'barb', 28, 15, ts_rgb(250, 214, 78), ts_rgb(255, 240, 190), ts_rgb(244, 136, 66), ts_rgb(30, 28, 34)),
    ('tropical 霓虹脂鲤', 'spindle', 'neon', 34, 18, ts_rgb(28, 96, 200), ts_rgb(236, 244, 250), ts_rgb(110, 228, 250), ts_rgb(250, 72, 58)),
    ('japanese 别甲(锦鲤)', 'koi', 'bekko', 46, 19, ts_rgb(246, 244, 236), ts_rgb(250, 248, 242), ts_rgb(244, 238, 228), ts_rgb(34, 34, 40)),
    ('caribbean 狮子鱼', 'oval', 'lion', 38, 26, ts_rgb(246, 224, 206), ts_rgb(252, 242, 232), ts_rgb(214, 88, 60), ts_rgb(140, 48, 38)),
    ('caribbean 梭鱼', 'slim', 'barracuda', 54, 14, ts_rgb(86, 112, 134), ts_rgb(238, 244, 248), ts_rgb(98, 118, 132), ts_rgb(214, 226, 234)),
]


def sheet_sprites(out):
    Z = 6
    cell_w, cell_h = 380, 190
    rows = (len(SPECS) + 1) // 2
    img = gradient_bg(cell_w * 2, cell_h * rows, (32, 84, 108), (10, 34, 52))
    d = ImageDraw.Draw(img)
    for i, (name, shape, pat, w, h, body, belly, fin, patch) in enumerate(SPECS):
        f = make_sprite(shape, pat, w, h, body, belly, fin, patch)
        # 放大绘制：先在 1x 小图画再放大
        tile = gradient_bg(cell_w, cell_h, (42, 108, 128), (14, 44, 64))
        td = ImageDraw.Draw(tile)
        if shape != 'jelly':
            draw_fish(tile, f, cell_w // 2, cell_h // 2, scale=2.2, pitch=0.0, phase=0.8)
        else:
            draw_fish(tile, f, cell_w // 2, cell_h // 2, scale=2.4, pitch=0.0, phase=0.0)
        tile = tile.resize((cell_w * 2 // 2, cell_h * 2 // 2), Image.NEAREST)
        col, row = i % 2, i // 2
        img.paste(tile.resize((cell_w, cell_h), Image.NEAREST), (col * cell_w, row * cell_h))
        d.rectangle([col * cell_w, row * cell_h, col * cell_w + cell_w - 1, row * cell_h + cell_h - 1], outline=(90, 130, 150))
        d.text((col * cell_w + 8, row * cell_h + 6), f"{name}  {w}x{h}", fill=(235, 240, 235))
    img.save(out)


def sheet_motion(out):
    # 锦鲤：一个尾摆周期 8 帧（上排）；俯仰/掉头/远近（下排）
    spec = SPECS[1]
    name, shape, pat, w, h, body, belly, fin, patch = spec
    f = make_sprite(shape, pat, w, h, body, belly, fin, patch)
    W, H = 360, 220
    cols, rows = 4, 4
    img = gradient_bg(W * cols, H * rows, (58, 120, 130), (16, 48, 64))
    d = ImageDraw.Draw(img)
    # 上排：8 帧尾摆
    for i in range(8):
        tile = gradient_bg(W, H, (58, 120, 130), (16, 48, 64))
        ph = i / 8 * 2 * math.pi
        draw_fish(tile, f, W // 2, H // 2, scale=1.6, pitch=0.0, phase=ph, thrust=0.8)
        col, row = i % 4, i // 4
        img.paste(tile, (col * W, row * H))
        d.rectangle([col * W, row * H, col * W + W - 1, row * H + H - 1], outline=(85, 125, 140))
        d.text((col * W + 8, row * H + 6), f"koi tail phase {i}/8", fill=(235, 240, 235))
    # 下排：俯仰 3 档 + 掉头序列 4 帧
    items = []
    for k, (pt, lab) in enumerate([(-0.45, 'pitch up -0.45'), (0.0, 'pitch 0'), (0.45, 'pitch down +0.45')]):
        items.append(('normal', pt, None, 1.0, lab))
    for pr in (0.15, 0.35, 0.5, 0.7, 0.9):
        items.append(('turn', 0.0, pr, 1.0, f"turn {pr:.2f}"))
    for idx, it in enumerate(items):
        sub = gradient_bg(W, H // 2, (58, 120, 130), (16, 48, 64))
        kind, pt, pr, sc, lab = it
        if kind == 'normal':
            draw_fish(sub, f, W // 2, 70, scale=1.4, pitch=pt, phase=1.0, thrust=0.8)
        else:
            draw_fish(sub, f, W // 2, 70, scale=1.4, pitch=0.0, phase=1.0, thrust=1.0,
                      turn_pr=pr, turn_from=1, facing=-1)
        col, row = idx % 4, 2 + idx // 4
        img.paste(sub, (col * W, row * H + (H // 2 if idx // 4 == 0 else 0)))
        d.rectangle([col * W, row * H + (H // 2 if idx // 4 == 0 else 0),
                     col * W + W - 1, row * H + (H // 2 if idx // 4 == 0 else 0) + H // 2 - 1], outline=(85, 125, 140))
        d.text((col * W + 8, row * H + (H // 2 if idx // 4 == 0 else 0) + 6), lab, fill=(235, 240, 235))
    img.save(out)


if __name__ == '__main__':
    od = os.path.join(os.path.dirname(__file__), '..', 'art_src', 'preview')
    os.makedirs(od, exist_ok=True)
    sheet_sprites(os.path.join(od, 'fish_sprites.png'))
    sheet_motion(os.path.join(od, 'fish_motion.png'))
    print('saved', od)
