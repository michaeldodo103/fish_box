"""生成中式锦鲤游动的 GIF 预览（离线复刻 fish.c 的运动与绘制，用于直观核对观感）。
usage: py -3 tools/fish_gif.py
"""
import math, os, shutil, subprocess, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fish_preview import make_sprite, draw_fish, MOT, SPECS, TS_PI
from PIL import Image

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
BG = os.path.join(ROOT, 'assets_src', 'zh_bg.png')
OUT_DIR = os.path.join(ROOT, 'art_src', 'preview')


def new_state(f, x, y, tx, ty, speed, z, facing):
    return dict(f=f, x=x, y=y, vx=0.0, vy=0.0, tx=tx, ty=ty, phase=0.0, speed=speed,
                thrust=0.85, pitch=0.0, dir=facing, want_t=0.0, turn_t=0.0, turn_dur=0.55,
                turn_from=facing, z=z, tgt=0)


def step(st, dt, targets, hold=0.25):
    f = st['f']
    if st.get('hold', 0.0) > 0.0:
        st['hold'] -= dt
    dx = st['tx'] - st['x']
    dy = st['ty'] - st['y']
    d = math.hypot(dx, dy) + 1e-3
    if d < 8.0 and st.get('hold', 0.0) <= 0.0:
        st['tgt'] = (st['tgt'] + 1) % len(targets)
        st['tx'], st['ty'] = targets[st['tgt']]
        st['hold'] = hold
        dx = st['tx'] - st['x']
        dy = st['ty'] - st['y']
        d = math.hypot(dx, dy) + 1e-3
    if st['turn_t'] <= 0.0 and d > 16.0 and abs(dx) > 9.0:
        want = 1 if dx > 0 else -1
        if want != st['dir']:
            st['want_t'] += dt
            if st['want_t'] >= 0.12:
                st['turn_from'] = st['dir']
                st['dir'] = want
                st['turn_t'] = 0.55
                st['turn_dur'] = 0.55
                st['want_t'] = 0.0
        else:
            st['want_t'] = 0.0
    if st['turn_t'] > 0.0:
        st['turn_t'] = max(0.0, st['turn_t'] - dt)
    thrust = 0.85
    sm = 0.72 + 0.46 * thrust
    tvx = dx / d * st['speed'] * sm
    tvy = dy / d * st['speed'] * sm
    k = min(0.5, dt * 2.6)
    st['vx'] += (tvx - st['vx']) * k
    st['vy'] += (tvy - st['vy']) * k
    st['x'] += st['vx'] * dt
    st['y'] += st['vy'] * dt
    spd = math.hypot(st['vx'], st['vy'])
    pt = 0.0
    if spd > 4.0:
        pt = math.atan2(st['vy'], abs(st['vx']) + 8.0)
        pt = max(-0.50, min(0.50, pt))
        pt *= spd / (spd + 6.0)
    if st['turn_t'] > 0.0:
        pt *= 0.35
    kp = min(0.6, dt * 4.5)
    st['pitch'] += (pt - st['pitch']) * kp
    st['phase'] += dt * 2.0 * math.pi * MOT[f.shape][2] * (0.65 + 0.55 * thrust)


def draw_state(img, st):
    f = st['f']
    pr = None
    if st['turn_t'] > 0.0:
        pr = 1.0 - st['turn_t'] / st['turn_dur']
        pr = min(1.0, max(0.0, pr))
    draw_fish(img, f, 180 + (st['x'] - 180) * st['z'], 170 + (st['y'] - 170) * st['z'],
              scale=st['z'], pitch=st['pitch'], phase=st['phase'], thrust=0.85,
              turn_pr=pr, turn_from=st['turn_from'], facing=st['dir'])


def main():
    base = Image.open(BG).convert('RGB')
    sp = {s[1:3]: s for s in SPECS}  # (shape, pat) -> spec tuple
    kohaku = make_sprite(*sp[('koi', 'kohacu')][1:9])
    tancho = make_sprite(*sp[('koi', 'tancho')][1:9])

    a = new_state(kohaku, 128, 224, 250, 252, 26.0, 0.96, 1)
    b = new_state(tancho, 242, 248, 116, 212, 25.0, 0.88, -1)
    ta = [(250, 252), (122, 210), (252, 208), (136, 258), (248, 226)]
    tb = [(116, 212), (250, 256), (128, 252), (246, 212), (140, 222)]
    dt = 0.085
    n = 60
    tmp = tempfile.mkdtemp(prefix='fishgif_')
    try:
        for i in range(n):
            frame = base.copy()
            order = sorted([a, b], key=lambda s: s['z'])
            for st in order:
                draw_state(frame, st)
            frame.save(os.path.join(tmp, f'f{i:03d}.png'))
            for st, tg in ((a, ta), (b, tb)):
                step(st, dt, tg)
        out = os.path.join(OUT_DIR, 'fish_motion_zh.gif')
        cmd = ['ffmpeg', '-y', '-loglevel', 'error', '-framerate', '12',
               '-i', os.path.join(tmp, 'f%03d.png'),
               '-vf', 'split[a][b];[a]palettegen=max_colors=160:stats_mode=diff[p];[b][p]paletteuse=dither=bayer:bayer_scale=4',
               out]
        subprocess.check_call(cmd)
        print('saved', out, os.path.getsize(out))
        # 同时存一张中间帧静帧，便于单图查看
        Image.open(os.path.join(tmp, 'f020.png')).save(os.path.join(OUT_DIR, 'fish_motion_zh_frame20.png'))
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    main()
