#!/usr/bin/env python3
"""Pack source images into build/assets.bin (AQAS v1) for the 4MB assets partition.

Format (little endian):
  header 16 B : magic "AQAS" | u16 version | u16 count | u32 total_size | u32 reserved
  entry 40 B  : name[22] | u32 offset | u32 len | u16 w | u16 h | u8 fmt | u8 rsvd | u32 crc32
  payload     : RGB565 little-endian, row-major, w*h*2 bytes (4-byte aligned)

Image decoding uses ffmpeg/ffprobe (no PIL needed). Source images are packed at
their native size; prepare exact-size PNGs in assets_src/ beforehand.
"""

import argparse
import json
import os
import re
import struct
import subprocess
import sys
import zlib

MAGIC = b"AQAS"
VERSION = 1
HDR_FMT = "<4sHHII"
ENT_FMT = "<22sIIHHBBI"
HDR_SIZE = struct.calcsize(HDR_FMT)
ENT_SIZE = struct.calcsize(ENT_FMT)
NAME_MAX = 21
NAME_RE = re.compile(r"^[A-Za-z0-9_]+$")
IMG_EXTS = (".png", ".jpg", ".jpeg")
FMT_RGB565 = 0


def probe_size(path):
    out = subprocess.check_output(
        [
            "ffprobe",
            "-v",
            "error",
            "-select_streams",
            "v:0",
            "-show_entries",
            "stream=width,height",
            "-of",
            "json",
            path,
        ]
    )
    streams = json.loads(out).get("streams") or []
    if not streams:
        raise RuntimeError(f"{path}: no image stream")
    st = streams[0]
    return int(st["width"]), int(st["height"])


def decode_rgb24(path, w, h):
    raw = subprocess.check_output(
        ["ffmpeg", "-v", "error", "-i", path, "-f", "rawvideo", "-pix_fmt", "rgb24", "-"]
    )
    need = w * h * 3
    if len(raw) != need:
        raise RuntimeError(f"{path}: decoded {len(raw)} bytes, expected {need}")
    return raw


BAYER4 = (
    (0, 8, 2, 10),
    (12, 4, 14, 6),
    (3, 11, 1, 9),
    (15, 7, 13, 5),
)
# 每个 Bayer 格对应的通道加性偏移（R/B 量化步长 8，G 步长 4），用于平滑渐变防色带
DITHER_RB = tuple((BAYER4[y][x] + 0.5) / 16.0 * 8.0 - 4.0 for y in range(4) for x in range(4))
DITHER_G = tuple((BAYER4[y][x] + 0.5) / 16.0 * 4.0 - 2.0 for y in range(4) for x in range(4))


def rgb24_to_rgb565le(raw, w, h, dither=True):
    """RGB24 -> RGB565 little-endian；dither=True 时用 4x4 Bayer 抖动抑制渐变色带。"""
    out = bytearray(w * h * 2)
    j = 0
    i = 0
    for y in range(h):
        row = (y & 3) << 2
        for x in range(w):
            r = raw[i]
            g = raw[i + 1]
            b = raw[i + 2]
            i += 3
            if dither:
                k = row + (x & 3)
                r = int(r + DITHER_RB[k])
                g = int(g + DITHER_G[k])
                b = int(b + DITHER_RB[k])
                r = 0 if r < 0 else (255 if r > 255 else r)
                g = 0 if g < 0 else (255 if g > 255 else g)
                b = 0 if b < 0 else (255 if b > 255 else b)
            v = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)
            out[j] = v & 0xFF
            out[j + 1] = v >> 8
            j += 2
    return bytes(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--src", required=True, help="source directory with .png files")
    ap.add_argument("--out", required=True, help="output pack path (build/assets.bin)")
    ap.add_argument("--max-bytes", type=int, default=4 * 1024 * 1024, help="partition size limit")
    args = ap.parse_args()

    src = os.path.abspath(args.src)
    out = os.path.abspath(args.out)
    os.makedirs(os.path.dirname(out), exist_ok=True)

    files = []
    if os.path.isdir(src):
        for fn in sorted(os.listdir(src)):
            if fn.lower().endswith(IMG_EXTS):
                files.append(os.path.join(src, fn))

    entries = []
    payloads = []
    seen = set()
    for path in files:
        name = os.path.splitext(os.path.basename(path))[0]
        if not NAME_RE.match(name):
            raise SystemExit(f"error: asset name '{name}' must match [A-Za-z0-9_]+")
        if len(name) > NAME_MAX:
            raise SystemExit(f"error: asset name '{name}' longer than {NAME_MAX} chars")
        if name in seen:
            raise SystemExit(f"error: duplicate asset name '{name}'")
        seen.add(name)
        w, h = probe_size(path)
        if w <= 0 or h <= 0 or w > 1024 or h > 1024:
            raise SystemExit(f"error: {name}: bad size {w}x{h}")
        rgb = decode_rgb24(path, w, h)
        pix = rgb24_to_rgb565le(rgb, w, h)
        crc = zlib.crc32(pix) & 0xFFFFFFFF
        entries.append((name, w, h, len(pix), crc))
        payloads.append(pix)

    count = len(entries)
    offset = HDR_SIZE + ENT_SIZE * count
    table = bytearray()
    body = bytearray()
    rows = []
    for (name, w, h, ln, crc), pix in zip(entries, payloads):
        table += struct.pack(ENT_FMT, name.encode("ascii"), offset, ln, w, h, FMT_RGB565, 0, crc)
        body += pix
        rows.append((name, w, h, ln, offset, crc))
        offset += ln

    total = HDR_SIZE + len(table) + len(body)
    if total > args.max_bytes:
        raise SystemExit(f"error: pack {total} B exceeds limit {args.max_bytes} B")

    with open(out, "wb") as f:
        f.write(struct.pack(HDR_FMT, MAGIC, VERSION, count, total, 0))
        f.write(table)
        f.write(body)

    print(f"asset_pack: {count} asset(s), {total} B / {args.max_bytes} B ({total * 100.0 / args.max_bytes:.1f}%)")
    for name, w, h, ln, off, crc in rows:
        print(f"  {name:<14} {w}x{h:<4} {ln:>7} B  @0x{off:06X}  crc32={crc:08X}")
    print(f"  -> {out}")


if __name__ == "__main__":
    try:
        main()
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"error: command failed: {e}\n")
        sys.exit(1)
