"""主题鱼群离线预览：按各 theme_*.c 的鱼表在对应底图上模拟游动，用于目视核对鱼种/花纹/水层分布。
usage: py -3 tools/roster_gif.py [arctic|tropical|caribbean|japanese|all]
"""
import math, os, random, shutil, subprocess, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fish_preview import make_sprite, draw_fish, ts_rgb, sin_n, MOT, gradient_bg
from PIL import Image

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
OUT_DIR = os.path.join(ROOT, 'art_src', 'preview')

R = ts_rgb

# 每个主题：底图/鱼区/鱼表。鱼表项：(w,h,speed,body,belly,fin,patch,shape,pat,ylo,yhi)
THEMES = {
    'arctic': dict(bg='ar_bg.png', zone=(98, 242, 106, 276), fish=[
        (48, 17, 24, R(148, 136, 110), R(234, 228, 210), R(120, 110, 88), R(86, 76, 56), 'slim', 'speckle', 0.10, 0.65),
        (40, 15, 26, R(154, 142, 116), R(236, 230, 214), R(126, 116, 94), R(92, 82, 62), 'slim', 'speckle', 0.20, 0.75),
        (24, 9, 42, R(96, 140, 170), R(240, 247, 250), R(186, 214, 228), R(232, 244, 250), 'slim', 'capelin', 0.08, 0.55),
        (22, 9, 44, R(104, 148, 178), R(244, 248, 250), R(190, 216, 230), R(238, 248, 252), 'slim', 'capelin', 0.05, 0.50),
        (23, 9, 40, R(90, 134, 164), R(236, 244, 248), R(180, 210, 226), R(226, 240, 248), 'slim', 'capelin', 0.10, 0.58),
        (21, 8, 45, R(110, 152, 180), R(246, 250, 252), R(192, 218, 232), R(240, 250, 252), 'slim', 'capelin', 0.06, 0.48),
        (44, 17, 32, R(58, 88, 84), R(250, 204, 172), R(240, 118, 56), R(250, 112, 48), 'slim', 'char', 0.25, 0.85),
        (38, 15, 34, R(52, 82, 80), R(248, 196, 158), R(238, 110, 50), R(248, 96, 40), 'slim', 'char', 0.20, 0.80),
        (36, 26, 15, R(88, 118, 150), R(204, 222, 236), R(132, 158, 184), R(48, 64, 92), 'oval', 'lump', 0.62, 0.96),
        (46, 18, 13, R(92, 86, 82), R(198, 200, 202), R(72, 70, 72), R(150, 148, 142), 'oval', 'flat', 0.72, 0.98),
        (26, 38, 13, R(200, 238, 250), R(246, 200, 232), R(186, 222, 244), 0xFFFF, 'jelly', 'jelly', 0.0, 0.0),
        (22, 32, 11, R(206, 240, 250), R(242, 206, 232), R(190, 224, 244), 0xFFFF, 'jelly', 'jelly', 0.0, 0.0),
    ]),
    'tropical': dict(bg=None, zone=(46, 314, 44, 268), fish=[
        (42, 22, 30, 0xF9A2, 0xFE8C, 0xF2C3, 0, 'spindle', 'plain', 0.25, 0.85),
        (28, 15, 46, R(250, 214, 78), R(255, 240, 190), R(244, 136, 66), R(30, 28, 34), 'spindle', 'barb', 0.10, 0.60),
        (34, 18, 38, R(28, 96, 200), R(236, 244, 250), R(110, 228, 250), R(250, 72, 58), 'spindle', 'neon', 0.20, 0.70),
        (32, 17, 34, 0xF906, 0xFE9A, 0xF126, 0, 'spindle', 'plain', 0.20, 0.80),
        (26, 14, 52, 0x1DCB, 0xAF77, 0x10C9, 0, 'spindle', 'plain', 0.08, 0.55),
    ]),
    'caribbean': dict(bg='cb_bg.png', zone=(96, 262, 80, 235), fish=[
        (32, 18, 36, R(255, 122, 16), R(255, 170, 70), R(255, 150, 40), 0xFFFF, 'oval', 'clown', 0.50, 0.95),
        (30, 17, 34, R(255, 122, 16), R(255, 170, 70), R(255, 150, 40), 0xFFFF, 'oval', 'clown', 0.50, 0.95),
        (38, 20, 34, R(20, 92, 220), R(90, 160, 245), R(255, 220, 50), R(10, 20, 60), 'oval', 'tang', 0.15, 0.70),
        (35, 19, 36, R(20, 92, 220), R(90, 160, 245), R(255, 220, 50), R(10, 20, 60), 'oval', 'tang', 0.15, 0.70),
        (40, 17, 42, R(205, 215, 225), R(245, 248, 250), R(255, 215, 60), R(255, 205, 50), 'oval', 'snapper', 0.10, 0.65),
        (37, 16, 44, R(205, 215, 225), R(245, 248, 250), R(255, 215, 60), R(255, 205, 50), 'oval', 'snapper', 0.10, 0.65),
        (38, 26, 18, R(246, 224, 206), R(252, 242, 232), R(214, 88, 60), R(140, 48, 38), 'oval', 'lion', 0.45, 0.95),
        (54, 14, 30, R(86, 112, 134), R(238, 244, 248), R(98, 118, 132), R(214, 226, 234), 'slim', 'barracuda', 0.00, 0.55),
    ]),
    'japanese': dict(bg='jp_bg.png', zone=(102, 258, 150, 282), fish=[
        (48, 20, 16, 0xFFFF, R(232, 232, 224), R(250, 150, 110), R(232, 34, 34), 'koi', 'kohacu', 0.30, 0.95),
        (44, 19, 15, R(255, 202, 44), R(255, 236, 142), R(255, 168, 40), 0xFFFF, 'koi', 'gold', 0.30, 0.95),
        (46, 19, 15, R(246, 244, 236), R(250, 248, 242), R(244, 238, 228), R(34, 34, 40), 'koi', 'bekko', 0.30, 0.95),
        (24, 10, 30, R(74, 128, 140), R(232, 238, 232), R(176, 208, 208), R(214, 226, 214), 'slim', 'medaka', 0.12, 0.80),
        (23, 10, 32, R(74, 128, 140), R(232, 238, 232), R(176, 208, 208), R(214, 226, 214), 'slim', 'medaka', 0.12, 0.80),
        (25, 10, 28, R(244, 188, 104), R(255, 232, 178), R(250, 204, 122), R(255, 222, 150), 'slim', 'medaka', 0.12, 0.80),
        (22, 9, 34, R(246, 194, 110), R(255, 234, 184), R(250, 206, 126), R(255, 224, 154), 'slim', 'medaka', 0.12, 0.80),
    ]),
}


def pick_target(st, rnd, zone):
    x0, x1, y0, y1 = zone
    cx, rx = (x0 + x1) / 2, (x1 - x0) / 2
    yc = y0 + (y1 - y0) * (st['ylo'] + st['yhi']) * 0.5
    yr = (y1 - y0) * (st['yhi'] - st['ylo']) * 0.5 if st['yhi'] > st['ylo'] else (y1 - y0) * 0.5
    if st['yhi'] <= st['ylo']:
        yc = (y0 + y1) / 2
    for _ in range(12):
        dx = rnd.random() * 2 - 1
        dy = rnd.random() * 2 - 1
        if dx * dx + dy * dy <= 1.0:
            st['tx'] = cx + dx * rx
            st['ty'] = yc + dy * yr
            return
    st['tx'], st['ty'] = cx, yc


def make_st(spec, i, rnd, zone):
    (w, h, speed, body, belly, fin, patch, shape, pat, ylo, yhi) = spec
    f = make_sprite(shape, pat, w, h, body, belly, fin, patch)
    x0, x1, y0, y1 = zone
    st = dict(f=f, x=x0 + rnd.random() * (x1 - x0), y=y0 + rnd.random() * (y1 - y0),
              vx=0.0, vy=0.0, phase=rnd.random() * 6.28, speed=speed, ylo=ylo, yhi=yhi,
              dir=1 if i % 2 else -1, want_t=0.0, turn_t=0.0, turn_dur=MOT[shape][4], turn_from=1,
              thrust=0.7, thrust_t=0.6 + rnd.random() * 1.0, thrusting=True, pitch=0.0,
              z=0.86 + 0.18 * ((i * 37) % 10) / 9.0)
    st['turn_from'] = st['dir']
    pick_target(st, rnd, zone)
    return st


def step(st, dt, rnd, zone):
    x0, x1, y0, y1 = zone
    f = st['f']
    shape = f.shape
    m = MOT[shape]
    jelly = shape == 'jelly'
    dx = st['tx'] - st['x']
    dy = st['ty'] - st['y']
    d = math.hypot(dx, dy) + 1e-3
    if d < 14.0:
        pick_target(st, rnd, zone)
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
    else:
        sm = 0.55 + 0.75 * (0.5 - 0.5 * sin_n(st['phase']))
    tvx = dx / d * st['speed'] * sm
    tvy = dy / d * st['speed'] * sm + sin_n(st['phase'] * 0.37) * 5.0
    k = min(0.5, dt * 2.6)
    st['vx'] += (tvx - st['vx']) * k
    st['vy'] += (tvy - st['vy']) * k
    st['x'] += st['vx'] * dt
    st['y'] += st['vy'] * dt
    if st['x'] < x0 or st['x'] > x1 or st['y'] < y0 or st['y'] > y1:
        pick_target(st, rnd, zone)
    if not jelly:
        spd = math.hypot(st['vx'], st['vy'])
        pt = 0.0
        if spd > 4.0:
            pt = math.atan2(st['vy'], abs(st['vx']) + 8.0)
            pt = max(-m[3], min(m[3], pt)) * spd / (spd + 6.0)
        if st['turn_t'] > 0.0:
            pt *= 0.35
        st['pitch'] += (pt - st['pitch']) * min(0.6, dt * 4.5)
        st['phase'] += dt * 2.0 * math.pi * m[2] * (0.65 + 0.55 * st['thrust'])
    else:
        st['phase'] += dt * 2.0


def draw_state(img, st):
    pr = None
    if st['turn_t'] > 0.0:
        pr = min(1.0, max(0.0, 1.0 - st['turn_t'] / st['turn_dur']))
    draw_fish(img, st['f'], 180 + (st['x'] - 180) * st['z'], 170 + (st['y'] - 170) * st['z'],
              scale=st['z'], pitch=st['pitch'], phase=st['phase'], thrust=st['thrust'],
              turn_pr=pr, turn_from=st['turn_from'], facing=st['dir'], vx=st['vx'])


def run_theme(name):
    th = THEMES[name]
    rnd = random.Random(20261221 + sum(ord(c) for c in name))
    if th['bg']:
        base = Image.open(os.path.join(ROOT, 'assets_src', th['bg'])).convert('RGB')
    else:
        base = gradient_bg(360, 360, '#5aa9c2' if False else (96, 176, 198), (18, 96, 130))
    zone = th['zone']
    states = [make_st(spec, i, rnd, zone) for i, spec in enumerate(th['fish'])]
    for _ in range(20):
        for st in states:
            step(st, 1 / 12, rnd, zone)
    still = base.copy()
    for st in sorted(states, key=lambda s: s['z']):
        draw_state(still, st)
    still.save(os.path.join(OUT_DIR, f'roster_{name}_still.png'))

    dt = 1 / 12
    n = 60
    tmp = tempfile.mkdtemp(prefix='roster_')
    try:
        for i in range(n):
            frame = base.copy()
            for st in sorted(states, key=lambda s: s['z']):
                draw_state(frame, st)
            frame.save(os.path.join(tmp, f'f{i:03d}.png'))
            for st in states:
                step(st, dt, rnd, zone)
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
    arg = sys.argv[1] if len(sys.argv) > 1 else 'all'
    names = list(THEMES) if arg == 'all' else [arg]
    for nm in names:
        run_theme(nm)


if __name__ == '__main__':
    main()
