"""主题鱼群离线预览：按各 theme_*.c 的鱼表/水域/新分布算法在对应底图上模拟游动。
用途：目视核对鱼种/花纹、活动水域是否铺满画面、鱼多时是否仍清爽（分离 + 深度分层 + 群游）。
usage: py -3 tools/roster_gif.py [tropical|chinese|caribbean|japanese|arctic|all] [--still]
"""
import math, os, random, shutil, subprocess, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fish_preview import make_sprite, draw_fish, ts_rgb, sin_n, MOT, gradient_bg
from PIL import Image, ImageDraw
import numpy as np

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
OUT_DIR = os.path.join(ROOT, 'art_src', 'preview')

R = ts_rgb
CIRC_R = 172.0  # 圆形屏可见安全半径（与 tank_scene.c ts_zone_ok 一致）

# 每个主题：底图 / 水域多边形（屏幕像素，与 theme_*.c 的 fish_zone 一致）/ bbox / 鱼表
# 鱼表项：(w,h,speed,body,belly,fin,patch,shape,pat,ylo,yhi)
THEMES = {
    'arctic': dict(
        bg='ar_bg.png', bbox=(62, 298, 96, 290),
        poly=[(118, 96), (242, 96), (268, 118), (288, 150), (298, 190), (294, 230),
              (280, 262), (258, 282), (225, 290), (135, 290), (102, 282), (80, 262),
              (66, 230), (62, 190), (74, 150), (96, 118)],
        fish=[
            (48, 17, 24, R(148, 136, 110), R(234, 228, 210), R(120, 110, 88), R(86, 76, 56), 'slim', 'speckle', 0.10, 0.75),
            (40, 15, 26, R(154, 142, 116), R(236, 230, 214), R(126, 116, 94), R(92, 82, 62), 'slim', 'speckle', 0.20, 0.80),
            (24, 9, 42, R(96, 140, 170), R(240, 247, 250), R(186, 214, 228), R(232, 244, 250), 'slim', 'capelin', 0.05, 0.58),
            (22, 9, 44, R(104, 148, 178), R(244, 248, 250), R(190, 216, 230), R(238, 248, 252), 'slim', 'capelin', 0.05, 0.58),
            (23, 9, 40, R(90, 134, 164), R(236, 244, 248), R(180, 210, 226), R(226, 240, 248), 'slim', 'capelin', 0.05, 0.58),
            (21, 8, 45, R(110, 152, 180), R(246, 250, 252), R(192, 218, 232), R(240, 250, 252), 'slim', 'capelin', 0.05, 0.58),
            (44, 17, 32, R(58, 88, 84), R(250, 204, 172), R(240, 118, 56), R(250, 112, 48), 'slim', 'char', 0.25, 0.88),
            (38, 15, 34, R(52, 82, 80), R(248, 196, 158), R(238, 110, 50), R(248, 96, 40), 'slim', 'char', 0.25, 0.88),
            (36, 26, 15, R(88, 118, 150), R(204, 222, 236), R(132, 158, 184), R(48, 64, 92), 'oval', 'lump', 0.66, 0.98),
            (46, 18, 13, R(92, 86, 82), R(198, 200, 202), R(72, 70, 72), R(150, 148, 142), 'oval', 'flat', 0.74, 1.0),
            (26, 38, 13, R(200, 238, 250), R(246, 200, 232), R(186, 222, 244), 0xFFFF, 'jelly', 'jelly', 0.30, 0.85),
            (22, 32, 11, R(206, 240, 250), R(242, 206, 232), R(190, 224, 244), 0xFFFF, 'jelly', 'jelly', 0.30, 0.85),
        ]),
    'tropical': dict(
        bg=None, bbox=(28, 332, 28, 290), poly=None,
        fish=[
            (42, 22, 30, 0xF9A2, 0xFE8C, 0xF2C3, 0, 'spindle', 'plain', 0.25, 0.85),
            (28, 15, 46, R(250, 214, 78), R(255, 240, 190), R(244, 136, 66), R(30, 28, 34), 'spindle', 'barb', 0.10, 0.60),
            (34, 18, 38, R(28, 96, 200), R(236, 244, 250), R(110, 228, 250), R(250, 72, 58), 'spindle', 'neon', 0.20, 0.70),
            (32, 17, 34, 0xF906, 0xFE9A, 0xF126, 0, 'spindle', 'plain', 0.20, 0.80),
            (26, 14, 52, 0x1DCB, 0xAF77, 0x10C9, 0, 'spindle', 'plain', 0.08, 0.55),
        ]),
    'chinese': dict(
        bg='zh_bg.png', bbox=(90, 254, 210, 302),
        poly=[(140, 212), (222, 212), (244, 228), (252, 246), (248, 266), (236, 288),
              (214, 300), (150, 300), (118, 290), (102, 270), (94, 250), (108, 232), (124, 220)],
        fish=[
            (54, 22, 19, 0xFFFF, 0xF7BE, 0xFB8E, 0xF9E2, 'koi', 'kohacu', 0.0, 0.0),
            (48, 19, 21, 0xFFFF, 0xF7BE, 0xFB8E, 0xF800, 'koi', 'tancho', 0.0, 0.0),
            (52, 20, 18, 0xFDE7, 0xFFE0, 0xFD40, 0xFFFF, 'koi', 'gold', 0.0, 0.0),
            (50, 19, 22, 0x2146, 0x8410, 0x39E7, 0xEF7D, 'koi', 'ink', 0.0, 0.0),
        ]),
    'caribbean': dict(
        bg='cb_bg.png', bbox=(56, 324, 58, 286),
        poly=[(58, 58), (302, 58), (322, 92), (306, 126), (288, 152), (276, 186), (264, 218),
              (250, 246), (230, 266), (208, 280), (180, 285), (152, 280), (136, 262),
              (132, 238), (120, 210), (108, 178), (96, 150), (80, 120), (62, 90)],
        fish=[
            (32, 18, 36, R(255, 122, 16), R(255, 170, 70), R(255, 150, 40), 0xFFFF, 'oval', 'clown', 0.50, 0.95),
            (30, 17, 34, R(255, 122, 16), R(255, 170, 70), R(255, 150, 40), 0xFFFF, 'oval', 'clown', 0.50, 0.95),
            (38, 20, 34, R(20, 92, 220), R(90, 160, 245), R(255, 220, 50), R(10, 20, 60), 'oval', 'tang', 0.18, 0.72),
            (35, 19, 36, R(20, 92, 220), R(90, 160, 245), R(255, 220, 50), R(10, 20, 60), 'oval', 'tang', 0.18, 0.72),
            (40, 17, 42, R(205, 215, 225), R(245, 248, 250), R(255, 215, 60), R(255, 205, 50), 'oval', 'snapper', 0.08, 0.60),
            (37, 16, 44, R(205, 215, 225), R(245, 248, 250), R(255, 215, 60), R(255, 205, 50), 'oval', 'snapper', 0.08, 0.60),
            (38, 26, 18, R(246, 224, 206), R(252, 242, 232), R(214, 88, 60), R(140, 48, 38), 'oval', 'lion', 0.42, 0.95),
            (54, 14, 30, R(86, 112, 134), R(238, 244, 248), R(98, 118, 132), R(214, 226, 234), 'slim', 'barracuda', 0.02, 0.52),
        ]),
    'japanese': dict(
        # 鱼只放进庭院左下角的水池（池面 x≈94..200, y≈270..308），空白庭园留白
        bg='jp_bg.png', bbox=(90, 205, 268, 312),
        poly=[(100, 274), (150, 270), (190, 276), (200, 288), (198, 300),
              (188, 308), (150, 309), (112, 307), (98, 298), (94, 286)],
        fish=[
            (38, 16, 16, 0xFFFF, R(232, 232, 224), R(250, 150, 110), R(232, 34, 34), 'koi', 'kohacu', 0.15, 0.90),
            (36, 15, 15, R(255, 202, 44), R(255, 236, 142), R(255, 168, 40), 0xFFFF, 'koi', 'gold', 0.15, 0.90),
            (21, 9, 28, R(74, 128, 140), R(232, 238, 232), R(176, 208, 208), R(214, 226, 214), 'slim', 'medaka', 0.10, 0.82),
            (20, 8, 30, R(74, 128, 140), R(232, 238, 232), R(176, 208, 208), R(214, 226, 214), 'slim', 'medaka', 0.10, 0.82),
            (21, 9, 27, R(244, 188, 104), R(255, 232, 178), R(250, 204, 122), R(255, 222, 150), 'slim', 'medaka', 0.10, 0.82),
            (19, 8, 32, R(246, 194, 110), R(255, 234, 184), R(250, 206, 126), R(255, 224, 154), 'slim', 'medaka', 0.10, 0.82),
        ]),
}

# M3.9 立体感参数（与各 theme_*.c 的 .fog/.glass/.caustic/.rays 一致）
FX = {
    'tropical':  dict(fog=(36, 122, 150),  glass=85, caustic=78, rays=65),
    'chinese':   dict(fog=(168, 178, 170), glass=32, caustic=20, rays=0),
    'caribbean': dict(fog=(32, 126, 186),  glass=85, caustic=80, rays=55),
    'japanese':  dict(fog=(182, 186, 170), glass=30, caustic=22, rays=0),
    'arctic':    dict(fog=(112, 170, 208), glass=85, caustic=46, rays=50),
}
FISH_ZMIN, FISH_ZMAX = 0.68, 1.16

_STATIC_FX = None


def _static_fx():
    """复刻 tank_scene.c fx_init：舷窗暗角 / 内壁高光环 / 顶光光柱（360x360 查找表）。"""
    global _STATIC_FX
    if _STATIC_FX is not None:
        return _STATIC_FX
    yy, xx = np.mgrid[0:360, 0:360].astype(np.float32)
    dx = xx + 0.5 - 180.0
    dy = yy + 0.5 - 180.0
    r = np.hypot(dx, dy)
    inside = r <= 180.0
    t = np.clip((r - 112.0) / 68.0, 0.0, 1.0)
    vig = (t * t * 64.0).astype(np.float32)
    vig[~inside] = 255.0
    band = np.clip(np.sin(np.pi * (r - 165.5) / 14.3), 0.0, None) * (r > 165.5)
    cang = np.cos(np.arctan2(dy, dx) + 2.356)
    d1 = np.clip(cang, 0.0, None) ** 3
    d2 = np.clip(-cang, 0.0, None) ** 6
    rim = band * (0.62 * d1 + 0.20 * d2) * 255.0
    fy = yy + 0.5 + 90.0
    hw = 8.0 + 0.085 * fy
    beams = (-0.62, -0.34, -0.04, 0.30, 0.58)
    ssum = np.zeros_like(r)
    for k in beams:
        dd = np.abs(xx + 0.5 - (180.0 + k * fy)) / hw
        q = np.clip(1.0 - dd, 0.0, None)
        ssum += q * q
    vf = np.clip(1.0 - yy / 330.0, 0.0, 1.0)
    ray = np.clip(ssum, 0.0, 1.0) * vf * 255.0
    _STATIC_FX = (vig, rim, ray, inside)
    return _STATIC_FX


def apply_static_fx(base, fx, bf=1.0):
    """把舷窗暗角/内壁高光/顶光光柱烘焙进底图（对应 bg_finish，预览取白天 bf=1）。"""
    vig, rim, ray, inside = _static_fx()
    arr = np.asarray(base).astype(np.float32).copy()
    glass, rays = fx['glass'], fx['rays']
    if glass > 0:
        vig_gain = glass * (0.85 + 0.35 * (1.0 - bf)) * 2.56
        dark = vig * vig_gain / 256.0
        mul = np.clip(256.0 - dark, 150.0, 256.0) / 256.0
        arr *= mul[..., None]
        h = rim / 256.0
        rr = glass * 8.0 * (0.70 + 0.30 * bf) / 100.0
        rg = glass * 14.0 * (0.70 + 0.30 * bf) / 100.0
        rb = glass * 10.0 * (0.70 + 0.30 * bf) / 100.0
        arr[..., 0] += h * rr * 8.2
        arr[..., 1] += h * rg * 4.06
        arr[..., 2] += h * rb * 8.2
    if rays > 0:
        q = ray / 256.0
        rr = rays * 8.0 * (0.45 + 0.55 * bf) / 100.0
        rg = rays * 15.0 * (0.45 + 0.55 * bf) / 100.0
        rb = rays * 11.0 * (0.45 + 0.55 * bf) / 100.0
        arr[..., 0] += q * rr * 8.2
        arr[..., 1] += q * rg * 4.06
        arr[..., 2] += q * rb * 8.2
    arr[~inside] = 0.0  # 圆形屏：圆外全黑
    return Image.fromarray(np.clip(arr, 0, 255).astype(np.uint8))


def make_caustic(th, seed):
    rnd = random.Random(seed)
    xmin, xmax, ymin, ymax = th['bbox']
    blobs = []
    for _ in range(3):
        rx = 16 + rnd.randrange(14)
        ry = max(6, rx * 40 // 100)
        x0, x1 = xmin + rx + 6, xmax - rx - 6
        if x1 < x0:
            x0 = x1 = (xmin + xmax) * 0.5
        y0, y1 = ymin + ry + 8, ymin + (ymax - ymin) * 0.78
        if y1 < y0:
            y1 = y0
        blobs.append(dict(bx=x0 + rnd.random() * (x1 - x0), by=y0 + rnd.random() * (y1 - y0),
                          ax=12 + rnd.random() * 20, ay=7 + rnd.random() * 12,
                          w1=0.12 + rnd.random() * 0.16, w2=0.10 + rnd.random() * 0.14,
                          ph=rnd.random() * 2 * math.pi, rx=rx, ry=ry))
    return blobs


def make_motes(seed):
    rnd = random.Random(seed)
    motes = []
    for i in range(8 + 5):
        for _ in range(8):
            a = rnd.random() * 2 * math.pi
            rr = math.sqrt(rnd.random()) * 148.0
            x, y = 180 + math.cos(a) * rr, 180 + math.sin(a) * rr
            if 36 < x < 324 and 34 < y < 326:
                break
        front = i >= 8
        z = (0.55 + rnd.random() * 0.45) if front else (0.05 + rnd.random() * 0.40)
        motes.append(dict(x=x, y=y, z=z, front=front, ph=rnd.random() * 2 * math.pi))
    return motes


def overlay_caustic(arr, blobs, fx, t):
    A = fx['caustic']
    if A <= 0:
        return
    H, W, _ = arr.shape
    for b in blobs:
        cx = b['bx'] + b['ax'] * math.sin(b['w1'] * t + b['ph'])
        cy = b['by'] + b['ay'] * math.sin(b['w2'] * t + b['ph'] * 1.7)
        rx, ry = b['rx'], b['ry']
        cxi, cyi = int(round(cx)), int(round(cy))
        xa, xb = max(0, cxi - rx), min(W - 1, cxi + rx)
        ya, yb = max(0, cyi - ry), min(H - 1, cyi + ry)
        if xa > xb or ya > yb:
            continue
        xs = np.arange(xa, xb + 1, dtype=np.float32) - cxi
        ys = np.arange(ya, yb + 1, dtype=np.float32) - cyi
        q = (xs[None, :] / rx) ** 2 + (ys[:, None] / ry) ** 2
        w = np.clip(1.0 - q, 0.0, 1.0) ** 2 * 255.0
        a = w * A / 256.0
        reg = arr[ya:yb + 1, xa:xb + 1]
        reg[..., 0] += a * 11 / 256.0 * 8.2
        reg[..., 1] += a * 21 / 256.0 * 4.06
        reg[..., 2] += a * 16 / 256.0 * 8.2


def overlay_shadows(arr, states):
    H, W, _ = arr.shape
    for st in states:
        f = st['f']
        s = st['z']
        cx = 180 + (st['x'] - 180) * s
        cy = 170 + (st['y'] - 170) * s
        jelly = f.shape == 'jelly'
        rx = (0.30 if jelly else 0.40) * f.w * s
        ry = (0.14 if jelly else 0.26) * f.h * s + 1.2
        ox = cx + f.w * s * 0.06
        oy = cy + f.h * s * 0.34 + 2.0
        zn = min(1.0, max(0.0, (s - FISH_ZMIN) / (FISH_ZMAX - FISH_ZMIN)))
        amax = (10 + 8 * zn) if jelly else (30 + 22 * zn)
        xa = max(0, int(math.floor(ox - rx)))
        xb = min(W - 1, int(math.ceil(ox + rx)))
        ya = max(0, int(math.floor(oy - ry)))
        yb = min(H - 1, int(math.ceil(oy + ry)))
        if xa > xb or ya > yb:
            continue
        xs = (np.arange(xa, xb + 1, dtype=np.float32) - ox) / rx
        ys = (np.arange(ya, yb + 1, dtype=np.float32) - oy) / ry
        q = xs[None, :] ** 2 + ys[:, None] ** 2
        e = np.clip(1.0 - q, 0.0, 1.0)
        a = (e * e) * (amax / 256.0)
        arr[ya:yb + 1, xa:xb + 1] *= (1.0 - a[..., None])


def overlay_motes(arr, motes, front, t):
    if front is None:
        return
    H, W, _ = arr.shape
    for m in motes:
        if m['front'] != front:
            continue
        x = int(round(m['x'] + 4.0 * math.sin(0.31 * t + m['ph'])))
        y = int(round(m['y'] + 3.0 * math.sin(0.23 * t + m['ph'] * 1.3)))
        if x < 2 or x >= W - 2 or y < 2 or y >= H - 2:
            continue
        tw = 0.55 + 0.45 * math.sin((0.6 + 0.8 * m['z']) * t + m['ph'])
        a = ((58 + 86 * m['z']) if front else (22 + 58 * m['z'])) * tw
        ar = a * (16 if front else 13) / 256.0 * 8.2
        ag = a * (24 if front else 21) / 256.0 * 4.06
        ab = a * (28 if front else 25) / 256.0 * 8.2
        arr[y, x] += (ar, ag, ab)
        if front and m['z'] > 0.72:
            arr[y, x + 1] += (ar * 0.5, ag * 0.5, ab * 0.5)
            arr[y + 1, x] += (ar * 0.5, ag * 0.5, ab * 0.5)
            arr[y + 1, x + 1] += (ar * 0.5, ag * 0.5, ab * 0.5)


SCHOOL_PATS = ('capelin', 'medaka')


def in_poly(x, y, poly):
    inside = False
    n = len(poly)
    j = n - 1
    for i in range(n):
        xi, yi = poly[i]
        xj, yj = poly[j]
        if (yi > y) != (yj > y) and x < (xj - xi) * (y - yi) / (yj - yi) + xi:
            inside = not inside
        j = i
    return inside


def zone_ok(zone, x, y, margin):
    dx, dy = x - 180.0, y - 180.0
    r = CIRC_R - margin
    if dx * dx + dy * dy > r * r:
        return False
    if zone.get('poly'):
        return in_poly(x, y, zone['poly'])
    x0, x1, y0, y1 = zone['bbox']
    return (x0 + margin <= x <= x1 - margin) and (y0 + margin <= y <= y1 - margin)


def fish_margin(st):
    z = st['z']
    return 0.32 * max(st['f'].w, st['f'].h) * z


def fish_radius(st):
    z = st['z']
    return 0.38 * max(st['f'].w, st['f'].h) * z


def yband(zone, st):
    x0, x1, y0, y1 = zone['bbox']
    if st['yhi'] > st['ylo']:
        return y0 + (y1 - y0) * st['ylo'], y0 + (y1 - y0) * st['yhi']
    return float(y0), float(y1)


def sample_zone(zone, y0, y1, margin, rnd):
    x0, x1, _, _ = zone['bbox']
    lo_x, hi_x = x0 + margin, x1 - margin
    lo_y, hi_y = y0 + margin, y1 - margin
    if hi_x <= lo_x or hi_y <= lo_y:
        return None
    for _ in range(24):
        x = lo_x + rnd.random() * (hi_x - lo_x)
        y = lo_y + rnd.random() * (hi_y - lo_y)
        if zone_ok(zone, x, y, margin):
            return x, y
    return None


def pick_target(st, idx, states, rnd, zone):
    """6 个候选里挑最空、且离当前位置较远的点（最远点采样 + 间距评分）。"""
    margin = fish_margin(st)
    y0, y1 = yband(zone, st)
    ri = fish_radius(st)
    best_sc, best = -1e9, None
    for _ in range(8):
        p = sample_zone(zone, y0, y1, margin, rnd)
        if not p:
            continue
        cx, cy = p
        sc = 1e6
        for j, o in enumerate(states):
            if j == idx or not o['ready']:
                continue
            if o['leader'] == idx:
                continue  # 自己的跟班跟着走，不占目标位
            if st['school'] == 2 and (j == st['leader'] or (o['school'] == 2 and o['leader'] == st['leader'])):
                continue
            ro = fish_radius(o)
            d = math.hypot(cx - o['x'], cy - o['y']) - (ri + ro)
            t = 0.85 * (math.hypot(cx - o['tx'], cy - o['ty']) - (ri + ro))
            sc = min(sc, d, t)
        sc += 0.35 * min(90.0, math.hypot(cx - st['x'], cy - st['y']))
        if sc > best_sc:
            best_sc, best = sc, (cx, cy)
    if best:
        st['tx'], st['ty'] = best
    else:
        st['tx'], st['ty'] = 180.0, 180.0


def make_states(th, rnd):
    zone = th
    states = []
    for i, spec in enumerate(th['fish']):
        (w, h, speed, body, belly, fin, patch, shape, pat, ylo, yhi) = spec
        f = make_sprite(shape, pat, w, h, body, belly, fin, patch)
        z_base = 0.74 + 0.36 * ((i * 0.618034 + 0.17) % 1.0)
        st = dict(f=f, idx=i, x=180.0, y=180.0, vx=0.0, vy=0.0, tx=180.0, ty=180.0,
                  phase=rnd.random() * 6.28, speed=speed, ylo=ylo, yhi=yhi,
                  dir=1 if i % 2 else -1, want_t=0.0, turn_t=0.0, turn_dur=MOT[shape][4], turn_from=1,
                  thrust=0.7, thrust_t=0.6 + rnd.random() * 1.0, thrusting=True, pitch=0.0,
                  z=z_base, z_base=z_base, school=0, leader=None, slot=0, ready=False, pat=pat)
        st['turn_from'] = st['dir']
        # 群游分配：毛鳞鱼 / 青鳉 同花纹为一个鱼群（第一条为群首）
        if pat in SCHOOL_PATS:
            lead, cnt = None, 0
            for o in states:
                if o['ready'] and o['f'].shape == shape and o['pat'] == pat:
                    cnt += 1
                    lead = o['idx'] if o['school'] == 1 else o['leader']
            if lead is None:
                st['school'], st['slot'] = 1, 0
            else:
                st['school'], st['leader'], st['slot'] = 2, lead, cnt
        if st['school'] == 2:
            ld = states[st['leader']]
            back = 16.0 + 10.0 * st['slot']
            side = (-1 if st['slot'] & 1 else 1) * (7.0 + 2.0 * ((st['slot'] - 1) // 2))
            st['x'] = ld['x'] - ld['dir'] * back
            st['y'] = ld['y'] + side
            if not zone_ok(zone, st['x'], st['y'], fish_margin(st)):
                st['x'], st['y'] = ld['x'], ld['y']
            st['ready'] = True
            st['tx'], st['ty'] = st['x'], st['y']
        else:
            pick_target(st, i, states, rnd, zone)  # 先挑一个空位当出生点
            st['x'], st['y'] = st['tx'], st['ty']
            st['ready'] = True
            pick_target(st, i, states, rnd, zone)  # 再挑远一点的目的地
        states.append(st)
    return states


def step(st, states, dt, rnd, zone, t):
    idx = st['idx']
    f = st['f']
    shape = f.shape
    m = MOT[shape]
    jelly = shape == 'jelly'
    margin = fish_margin(st)

    # 跟游：目标 = 群首身后槽位
    if st['school'] == 2:
        ld = states[st['leader']]
        back = 16.0 + 10.0 * st['slot']
        side = (-1 if st['slot'] & 1 else 1) * (7.0 + 2.0 * ((st['slot'] - 1) // 2))
        tx = ld['x'] - ld['dir'] * back
        ty = ld['y'] + side
        if not zone_ok(zone, tx, ty, margin * 0.5):
            tx, ty = ld['x'], ld['y']
        st['tx'], st['ty'] = tx, ty

    dx = st['tx'] - st['x']
    dy = st['ty'] - st['y']
    d = math.hypot(dx, dy) + 1e-3
    if d < 14.0 and st['school'] != 2:
        pick_target(st, idx, states, rnd, zone)
        dx = st['tx'] - st['x']
        dy = st['ty'] - st['y']
        d = math.hypot(dx, dy) + 1e-3

    if not jelly:
        if st['turn_t'] <= 0.0:
            want = st['dir']
            if d > 16.0 and abs(dx) > 9.0:
                want = 1 if dx > 0 else -1
            if want != st['dir']:
                st['want_t'] += dt
                if st['want_t'] >= 0.12:
                    st['turn_from'] = st['dir']
                    st['dir'] = want
                    st['turn_t'] = m[4]
                    st['turn_dur'] = m[4]
                    st['want_t'] = 0.0
            else:
                st['want_t'] = 0.0
        if st['turn_t'] > 0.0:
            st['turn_t'] = max(0.0, st['turn_t'] - dt)
        st['thrust_t'] -= dt
        if st['thrust_t'] <= 0.0:
            st['thrusting'] = not st['thrusting']
            st['thrust_t'] = (0.8 + rnd.random() * 0.9) if st['thrusting'] else (0.35 + rnd.random() * 0.45)
        tgt = 0.92 if st['thrusting'] else 0.18
        st['thrust'] += (tgt - st['thrust']) * min(0.5, dt * 3.2)
        sm = 0.72 + 0.46 * st['thrust']
        if st['school'] == 2:
            sm *= 1.12
    else:
        sm = 0.55 + 0.75 * (0.5 - 0.5 * sin_n(st['phase']))
    tvx = dx / d * st['speed'] * sm
    tvy = dy / d * st['speed'] * sm + sin_n(t * 1.15 + st['phase'] * 0.37) * 5.0

    # 分离转向：靠太近就侧向/上下让开（同群不互斥）
    if not jelly:
        ri = fish_radius(st)
        ax = ay = 0.0
        for j, o in enumerate(states):
            if j == idx or not o['ready'] or o['f'].shape == 'jelly':
                continue
            if st['school'] == 2 and (j == st['leader'] or (o['school'] == 2 and o['leader'] == st['leader'])):
                continue
            ddx = st['x'] - o['x']
            ddy = st['y'] - o['y']
            d2 = ddx * ddx + ddy * ddy
            md = ri + fish_radius(o) + 8.0
            if d2 >= md * md:
                continue
            if d2 < 1.0:
                ddx = -st['dir']
                ddy = 1.0 if (j & 1) else -1.0
                dd = 1.0
            else:
                dd = math.sqrt(d2)
            w = (md - dd) / md
            ax += ddx / dd * w * 60.0
            ay += ddy / dd * w * 95.0  # 纵向让位优先
        mag = math.hypot(ax, ay)
        maxa = st['speed'] * 1.3
        if mag > maxa:
            ax, ay = ax * maxa / mag, ay * maxa / mag
        tvx += ax
        tvy += ay

    k = min(0.5, dt * 2.6 * (1.5 if sm > 1.0 else 1.0))
    st['vx'] += (tvx - st['vx']) * k
    st['vy'] += (tvy - st['vy']) * k
    ox, oy = st['x'], st['y']
    st['x'] += st['vx'] * dt
    st['y'] += st['vy'] * dt

    # 水域边界：沿边滑动（硬约束，不越出水域/水池），再就近挑一个安全目标返回
    mb = margin * 0.45
    if not zone_ok(zone, st['x'], st['y'], mb):
        if zone_ok(zone, st['x'], oy, mb):
            st['y'] = oy
            st['vy'] *= -0.25
        elif zone_ok(zone, ox, st['y'], mb):
            st['x'] = ox
            st['vx'] *= -0.25
        else:
            st['x'], st['y'] = ox, oy
            st['vx'] *= 0.4
            st['vy'] *= 0.4
        if st['school'] != 2:
            y0, y1 = yband(zone, st)
            best_d, best = 1e9, None
            for _ in range(12):
                p = sample_zone(zone, y0, y1, margin, rnd)
                if not p:
                    continue
                dd = math.hypot(p[0] - st['x'], p[1] - st['y'])
                if dd > 12.0 and dd < best_d:
                    best_d, best = dd, p
            if best:
                st['tx'], st['ty'] = best

    if not jelly:
        spd = math.hypot(st['vx'], st['vy'])
        pt = 0.0
        if spd > 4.0:
            pt = math.atan2(st['vy'], abs(st['vx']) + 8.0)
            pt = max(-m[3], min(m[3], pt)) * spd / (spd + 6.0)
        if st['turn_t'] > 0.0:
            pt *= 0.35
        st['pitch'] += (pt - st['pitch']) * min(0.6, dt * 4.5)
        st['phase'] += dt * 2.0 * math.pi * m[2] * ((0.65 + 0.55 * st['thrust']) * (1.1 if st['school'] == 2 else 1.0))
    else:
        st['phase'] += dt * 2.0


def draw_state(img, st, fx=None):
    pr = None
    if st['turn_t'] > 0.0:
        pr = min(1.0, max(0.0, 1.0 - st['turn_t'] / st['turn_dur']))
    fog565, fq, bright = None, 0, 100
    if fx:
        zn = min(1.0, max(0.0, (st['z'] - FISH_ZMIN) / (FISH_ZMAX - FISH_ZMIN)))
        fq = int((1.0 - zn) * (1.0 - zn) * 80) + 1
        bright = int((80 + zn * 20) * 256 / 100)
        fog565 = ts_rgb(*fx['fog'])
    draw_fish(img, st['f'], 180 + (st['x'] - 180) * st['z'], 170 + (st['y'] - 170) * st['z'],
              scale=st['z'], pitch=st['pitch'], phase=st['phase'], thrust=st['thrust'],
              turn_pr=pr, turn_from=st['turn_from'], facing=st['dir'], vx=st['vx'],
              fog=fog565, fog_fq=fq, bright=bright)


def base_image(name, th):
    if th['bg']:
        return Image.open(os.path.join(ROOT, 'assets_src', th['bg'])).convert('RGB')
    im = gradient_bg(360, 360, (96, 176, 198), (18, 96, 130))
    # 近似热带程序的沙床，让底部边界有参照
    d = ImageDraw.Draw(im)
    pts = [(x, 292 + int(8.5 * math.sin(x * 0.021) + 4.5 * math.sin(x * 0.055 + 1.7))) for x in range(0, 361, 4)]
    d.polygon(pts + [(360, 360), (0, 360)], fill=(196, 206, 190))
    return im


def compose_frame(base_np, states, t, fx, blobs, motes):
    """按固件绘制顺序合成一帧：焦散 → 阴影 → 后景微粒 → 鱼（远→近）→ 前景微粒。"""
    arr = base_np.copy()
    overlay_caustic(arr, blobs, fx, t)
    overlay_shadows(arr, states)
    overlay_motes(arr, motes, False, t)
    frame = Image.fromarray(np.clip(arr, 0, 255).astype(np.uint8))
    for st in sorted(states, key=lambda s: s['z']):
        draw_state(frame, st, fx)
    arr = np.asarray(frame).astype(np.float32)
    overlay_motes(arr, motes, True, t)
    return Image.fromarray(np.clip(arr, 0, 255).astype(np.uint8))


def run_theme(name, still_only=False):
    th = THEMES[name]
    fx = FX[name]
    seed = 20261221 + sum(ord(c) for c in name)
    rnd = random.Random(seed)
    base = apply_static_fx(base_image(name, th), fx)
    base_np = np.asarray(base).astype(np.float32)
    blobs = make_caustic(th, seed + 7)
    motes = make_motes(seed + 11)
    states = make_states(th, rnd)
    dt = 1.0 / 20.0
    t = 0.0
    # 预热 3 s，避免出生瞬间的排布影响观感
    for _ in range(60):
        for st in states:
            step(st, states, dt, rnd, th, t)
        t += dt

    # 4 联走位图（每 7 s 一帧）：检查鱼群分布 / 立体感（雾化、阴影、焦散、微粒、舷窗）
    sheet = Image.new('RGB', (720, 720))
    for k in range(4):
        for _ in range(140):
            for st in states:
                step(st, states, dt, rnd, th, t)
            t += dt
        frame = compose_frame(base_np, states, t, fx, blobs, motes)
        sheet.paste(frame, ((k % 2) * 360, (k // 2) * 360))
        if k == 3:
            frame.save(os.path.join(OUT_DIR, f'roster_{name}_still.png'))
    sheet.save(os.path.join(OUT_DIR, f'roster_{name}_sheet.png'))

    # 分布指标：平均最近邻距离 / 占用四象限比例
    nn = []
    for i, a in enumerate(states):
        if a['f'].shape == 'jelly':
            continue
        ds = [math.hypot(a['x'] - b['x'], a['y'] - b['y']) for j, b in enumerate(states)
              if j != i and b['f'].shape != 'jelly']
        if ds:
            nn.append(min(ds))
    xs = [s['x'] for s in states]
    ys = [s['y'] for s in states]
    print(f'{name}: x {min(xs):.0f}..{max(xs):.0f} (mean {sum(xs)/len(xs):.0f}), '
          f'y {min(ys):.0f}..{max(ys):.0f} (mean {sum(ys)/len(ys):.0f}), '
          f'min-nn avg {sum(nn)/len(nn):.1f}px')
    if still_only:
        return

    n = 60
    tmp = tempfile.mkdtemp(prefix='roster_')
    try:
        for i in range(n):
            frame = compose_frame(base_np, states, t, fx, blobs, motes)
            frame.save(os.path.join(tmp, f'f{i:03d}.png'))
            for st in states:
                step(st, states, dt, rnd, th, t)
            t += dt
        out = os.path.join(OUT_DIR, f'roster_{name}.gif')
        cmd = ['ffmpeg', '-y', '-loglevel', 'error', '-framerate', '12',
               '-i', os.path.join(tmp, 'f%03d.png'),
               '-vf', 'split[a][b];[a]palettegen=max_colors=180:stats_mode=diff[p];[b][p]paletteuse=dither=bayer:bayer_scale=4',
               out]
        subprocess.check_call(cmd)
        print('saved', out, os.path.getsize(out))
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    still_only = '--still' in sys.argv
    arg = args[0] if args else 'all'
    names = list(THEMES) if arg == 'all' else [arg]
    for nm in names:
        run_theme(nm, still_only)


if __name__ == '__main__':
    main()
