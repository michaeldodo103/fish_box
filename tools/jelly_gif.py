"""生成北冰洋水母游动的 GIF 预览（离线复刻 fish.c 的新水母绘制，用于目视核对伞盖与触须连接、脉动幅度）。
usage: py -3 tools/jelly_gif.py
"""
import math, os, shutil, subprocess, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fish_preview import make_sprite, draw_fish, ts_rgb, sin_n
from PIL import Image

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
BG = os.path.join(ROOT, 'assets_src', 'ar_bg.png')
OUT_DIR = os.path.join(ROOT, 'art_src', 'preview')

SPECS = [
    # w, h, body, belly, fin, patch, 初速, 起点, 路径
    (26, 38, ts_rgb(200, 238, 250), ts_rgb(246, 200, 232), ts_rgb(186, 222, 244), 0xFFFF,
     13.0, (150, 150), [(150, 150), (178, 128), (196, 158), (160, 172), (138, 142)]),
    (22, 32, ts_rgb(206, 240, 250), ts_rgb(242, 206, 232), ts_rgb(190, 224, 244), 0xFFFF,
     11.0, (228, 192), [(228, 192), (206, 214), (236, 222), (246, 196), (214, 186)]),
]


def new_state(f, speed, start):
    return dict(f=f, x=start[0], y=start[1], vx=0.0, vy=0.0, tx=start[0], ty=start[1],
                phase=0.0, speed=speed, z=0.92, tgt=0)


def step(st, dt, targets):
    f = st['f']
    dx = st['tx'] - st['x']
    dy = st['ty'] - st['y']
    d = math.hypot(dx, dy) + 1e-3
    if d < 10.0:
        st['tgt'] = (st['tgt'] + 1) % len(targets)
        st['tx'], st['ty'] = targets[st['tgt']]
        dx = st['tx'] - st['x']
        dy = st['ty'] - st['y']
        d = math.hypot(dx, dy) + 1e-3
    pl = sin_n(st['phase'])
    sm = 0.55 + 0.75 * (0.5 - 0.5 * pl)
    tvx = dx / d * st['speed'] * sm
    tvy = dy / d * st['speed'] * sm + sin_n(st['t'] * 1.15 + st['phase'] * 0.37) * 5.0
    k = min(0.5, dt * 2.6)
    st['vx'] += (tvx - st['vx']) * k
    st['vy'] += (tvy - st['vy']) * k
    st['x'] += st['vx'] * dt
    st['y'] += st['vy'] * dt
    st['phase'] += dt * 2.0


def main():
    base = Image.open(BG).convert('RGB')
    states = []
    for (w, h, body, belly, fin, patch, speed, start, path) in SPECS:
        f = make_sprite('jelly', 'jelly', w, h, body, belly, fin, patch)
        st = new_state(f, speed, start)
        st['t'] = 0.0
        states.append((st, path))
    dt = 0.085
    n = 60
    tmp = tempfile.mkdtemp(prefix='jellygif_')
    try:
        for i in range(n):
            frame = base.copy()
            for st, path in sorted(states, key=lambda s: s[0]['z']):
                z = st['z']
                draw_fish(frame, st['f'], 180 + (st['x'] - 180) * z, 170 + (st['y'] - 170) * z,
                          scale=z, phase=st['phase'], vx=st['vx'])
            frame.save(os.path.join(tmp, f'f{i:03d}.png'))
            for st, path in sorted(states, key=lambda s: s[0]['z']):
                st['t'] += dt
                step(st, dt, path)
        out = os.path.join(OUT_DIR, 'jelly_motion_ar.gif')
        cmd = ['ffmpeg', '-y', '-loglevel', 'error', '-framerate', '12',
               '-i', os.path.join(tmp, 'f%03d.png'),
               '-vf', 'split[a][b];[a]palettegen=max_colors=160:stats_mode=diff[p];[b][p]paletteuse=dither=bayer:bayer_scale=4',
               out]
        subprocess.check_call(cmd)
        print('saved', out, os.path.getsize(out))
        Image.open(os.path.join(tmp, 'f020.png')).save(os.path.join(OUT_DIR, 'jelly_motion_ar_frame20.png'))
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    main()
