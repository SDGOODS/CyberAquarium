#!/usr/bin/env python3
# 赛博鱼缸（Cyber Aquarium）—— 谷仓次元屏移植版
# https://github.com/SDGOODS/CyberAquarium
#
# Copyright (c) 2026 深圳希德创新网络有限公司 (SDGOODS)
# 美术素材与打包格式来自 clocteck/holocubic-apps/CyberAquarium（GPL-3.0）
# SPDX-License-Identifier: GPL-3.0-or-later
"""CyberAquarium -> SDGOODS 360x360 asset baker.

Source art is 320x240 (HoloCubic). The round panel is 360x360, so every sprite
is resampled by 1.5x; the aquarium's logical coordinates stay 320x240 and the
renderer scales by 1.5 (see aqua_render.c).

RGB565 words are byte-swapped on the way out because the platform builds LVGL
with CONFIG_LV_COLOR_16_SWAP=y (lv_color_t stores the high byte first).

Output formats
  SAPK  sprite pack:  "SAPK" u16 ver u16 n, then n x { name[20] u16 w u16 h
                      u8 nframes u8 total u16 pad u32 off }, then RGB565 frames.
                      Frames 0..nframes-1 face right, the rest are mirrors.
  SBGP  backdrop pack: "SBGP" u16 n, then n x { name[20] u16 w u16 h u32 off }.
"""
import struct
import zlib
import re
import sys
import math
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont

SRC = Path("/tmp/holocubic-probe/holo/CyberAquarium")
PKG = SRC / "package"
OUT = Path(__file__).resolve().parents[1] / "main" / "assets"

SCALE = 1.5
TRANSPARENT_KEY = 0x0000


# ---------------------------------------------------------------- RGB565 I/O
def swap16(a: np.ndarray) -> np.ndarray:
    """Byte-swap RGB565 words for LV_COLOR_16_SWAP=1."""
    return ((a & 0xFF) << 8) | (a >> 8)


def parse_pak(path: Path):
    d = path.read_bytes()
    magic, w, h, n, total = struct.unpack_from("<4s4B", d, 0)
    assert magic == b"AQF1", (path, magic)
    step = w * h * 2
    frames = []
    for i in range(total):
        raw = d[8 + i * step:8 + (i + 1) * step]
        arr = np.frombuffer(raw, dtype="<u2").reshape(h, w)
        frames.append(arr)
    return w, h, n, frames


def to_rgba565(arr: np.ndarray) -> Image.Image:
    a = arr.astype(np.uint16)
    r = ((a >> 11) & 0x1F).astype(np.uint8) << 3
    g = ((a >> 5) & 0x3F).astype(np.uint8) << 2
    b = (a & 0x1F).astype(np.uint8) << 3
    rgba = np.dstack([r, g, b, np.where(a == 0, 0, 255).astype(np.uint8)])
    return Image.fromarray(rgba, "RGBA")


def from_rgba(img: Image.Image) -> np.ndarray:
    a = np.array(img)
    r = (a[:, :, 0].astype(np.uint16) >> 3) << 11
    g = (a[:, :, 1].astype(np.uint16) >> 2) << 5
    b = a[:, :, 2].astype(np.uint16) >> 3
    word = (r | g | b).astype(np.uint16)
    word = np.where(a[:, :, 3] >= 128, word, TRANSPARENT_KEY)
    # 0 is the transparency key; keep near-black art from vanishing.
    word = np.where((word == 0) & (a[:, :, 3] >= 128), 0x0821, word)
    return word.astype("<u2")


# ------------------------------------------------------ 帧稳定（去跳帧）
STAB_PAD = 4          # 每边补透明边，给对齐留余量，避免鳍被切

def shift_zero(a: np.ndarray, dx: int, dy: int) -> np.ndarray:
    """整数平移，空出来的地方填透明键（不能用 roll：会把尾巴卷到另一边）。"""
    if dx == 0 and dy == 0:
        return a
    h, w = a.shape
    out = np.full_like(a, TRANSPARENT_KEY)
    sx0, sx1 = max(0, -dx), min(w, w - dx)
    sy0, sy1 = max(0, -dy), min(h, h - dy)
    if sx1 > sx0 and sy1 > sy0:
        out[sy0 + dy:sy1 + dy, sx0 + dx:sx1 + dx] = a[sy0:sy1, sx0:sx1]
    return out


def stabilize(frames, tail_iou=0.75, max_shift=3.5):
    """对齐帧间质心，并裁掉末尾"转身"帧。

    chibi 的循环末尾 1~3 帧是**整条鱼转向镜头**的正面视图（锦鲤 f13~f15），
    播到它整条鱼就跳一下（实测质心跳 5.3px）。面积判据抓不住（正面视图面积
    与侧视接近），所以用**与多数票剪影的 IoU**：侧视摆尾 >0.8，正面 ~0.36。
    只裁**末尾连续**的那一段：中段偶有低 IoU（扑棱鳍）仍保留，否则循环会断。
    """
    masks = [f != TRANSPARENT_KEY for f in frames]
    stack = np.stack(masks)
    med = stack.sum(0) * 2 > len(masks)          # 多数票剪影 = "标准侧视"
    iou = [(m & med).sum() / max(1, (m | med).sum()) for m in masks]

    cut = len(frames)
    for i in range(len(frames) - 1, -1, -1):
        if iou[i] < tail_iou:
            cut = i
        else:
            break
    keep = list(range(cut))
    if len(keep) < 4:
        keep = list(range(len(frames)))          # 别把动画删光

    km = [masks[i] for i in keep]
    cx = np.array([np.nonzero(m)[1].mean() for m in km])
    cy = np.array([np.nonzero(m)[0].mean() for m in km])
    tx, ty = float(np.median(cx)), float(np.median(cy))
    out = [shift_zero(frames[i], int(round(tx - cx[k])), int(round(ty - cy[k])))
           for k, i in enumerate(keep)]
    return out


def stabilize_pair(frames, right_count):
    """右向帧做稳定 + 剔除离群；左向直接用镜像重建，保证两侧节奏一致。"""
    right = frames[:right_count]
    padded = [np.pad(f, STAB_PAD, constant_values=TRANSPARENT_KEY) for f in right]
    right = stabilize(padded)
    left = [f[:, ::-1].copy() for f in right]
    return right + left, len(right)


def scale_frame(img: Image.Image, factor=SCALE) -> Image.Image:
    w, h = img.size
    tw, th = max(1, round(w * factor)), max(1, round(h * factor))
    return img.resize((tw, th), Image.Resampling.LANCZOS)


def pack_frames(frames, right_count=None):
    """frames: list of RGB565 arrays (already right/left ordered)."""
    if right_count is None:
        right_count = len(frames)
    h, w = frames[0].shape
    out = bytearray()
    for f in frames:
        out.extend(swap16(f).astype("<u2").tobytes())
    return w, h, right_count, len(frames), bytes(out)


# ------------------------------------------------------------------ writer
class SpritePacks:
    def __init__(self):
        self.blobs = []          # (name, w, h, nframes, total, data)
        self.backdrops = []      # (name, w, h, data)

    def add(self, name, frames, right_count=None):
        w, h, n, total, data = pack_frames(frames, right_count)
        self.blobs.append((name, w, h, n, total, data))
        print(f"  + {name:22} {w:3}x{h:<3} frames={n}/{total} {len(data):>8} B")

    def add_backdrop(self, name, arr):
        h, w = arr.shape
        data = swap16(arr).astype("<u2").tobytes()
        self.backdrops.append((name, w, h, data))
        print(f"  + {name:22} {w:3}x{h:<3} backdrop     {len(data):>8} B")

    def write(self, path: Path):
        data_off = 0
        entries = b""
        body = b""
        for name, w, h, n, total, data in self.blobs:
            entries += struct.pack("<20sHHBBHI", name.encode(), w, h, n, total, 0, data_off)
            body += data
            data_off += len(data)
        path.write_bytes(b"SAPK" + struct.pack("<HH", 1, len(self.blobs)) + entries + body)
        print(f"  -> {path.name}: {path.stat().st_size} B, {len(self.blobs)} sprites")

        data_off = 0
        entries = b""
        body = b""
        for name, w, h, data in self.backdrops:
            entries += struct.pack("<20sHHI", name.encode(), w, h, data_off)
            body += data
            data_off += len(data)
        p = path.with_name("backdrops.bin")
        p.write_bytes(b"SBGP" + struct.pack("<H", len(self.backdrops)) + entries + body)
        print(f"  -> {p.name}: {p.stat().st_size} B, {len(self.backdrops)} backdrops")


# ------------------------------------------------------------------- chibi
CHIBI = ["clown", "ranchu", "flying", "moon", "whale", "koi", "manta", "sail"]


def bake_chibi(packs):
    print("[chibi]")
    for i, name in enumerate(CHIBI, 1):
        w, h, n, frames = parse_pak(PKG / "chibi" / f"q{i}.pak")
        scaled = [from_rgba(scale_frame(to_rgba565(f))) for f in frames]
        # 稳定后再重建镜像：正面视图帧被剔掉，身体质心逐帧对齐
        packed, nf = stabilize_pair(scaled, n)
        packs.add(f"chibi_{name}", packed, nf)
    # plant beds: 540x203 covers the round bottom edge when centred
    img = to_rgba565(parse_bmp_pixels(PKG / "chibi" / "qbed6.bmp"))
    img = img.resize((540, 203), Image.Resampling.LANCZOS)
    packs.add_backdrop("bed6", backdrop_array(img))


# ------------------------------------------------------------------ espresso
ESPRESSO = ["neon", "guppy", "black", "cory", "shrimp", "hatchet", "translucent",
            "molly", "puffer", "platy", "panchax", "loach", "notho"]


def bake_espresso(packs):
    print("[espresso]")
    for i, name in enumerate(ESPRESSO, 1):
        w, h, n, frames = parse_pak(PKG / "espresso" / f"f{i}.pak")
        scaled = [from_rgba(scale_frame(to_rgba565(f))) for f in frames]
        packed, nf = stabilize_pair(scaled, n)
        packs.add(f"esp_{name}", packed, nf)
    for i in range(2, 8):
        img = to_rgba565(parse_bmp_pixels(PKG / "espresso" / f"bg{i}.bmp"))
        # 576x278：比 1.5x 再放大一点，减少圆屏上方的纯黑区；左右各裁 48px
        img = img.resize((576, 278), Image.Resampling.LANCZOS)
        packs.add_backdrop(f"scene{i}", backdrop_array(img))


# ---------------------------------------------------------------------- neon
NEON_KEYS = ["large", "x_tail", "plume", "jelly", "minnow", "tetra",
             "blue_dart", "pink_tetra", "seahorse", "crab", "snail", "starfish"]


def neon_index():
    src = (PKG / "neon.lua").read_text(encoding="utf8")
    ent = re.findall(r'\["([a-z_0-9-]+)"\]=\{(\d+),(\d+),(\d+)\}', src)
    return {k: (int(i), int(w), int(h)) for k, i, w, h in ent}


def neon_frames():
    section = 145711
    raw = (PKG / "neon.pack").read_bytes()[:section]
    first = struct.unpack_from("<I", raw, 0)[0]
    n = first // 4 - 1
    offsets = struct.unpack_from("<%dI" % (n + 1), raw, 0)
    assert offsets[-1] == len(raw), (offsets[-1], len(raw))
    frames = []
    for i in range(n):
        blob = zlib.decompress(raw[offsets[i]:offsets[i + 1]])
        frames.append(blob)
    return frames


def bake_neon(packs):
    print("[neon]")
    idx = neon_index()
    rawframes = neon_frames()
    print(f"  {len(rawframes)} raw frames")

    def get(key):
        i, w, h = idx[key]
        blob = rawframes[i - 1]
        assert len(blob) == w * h * 2, (key, len(blob), w, h)
        return np.frombuffer(blob, dtype="<u2").reshape(h, w)

    for key in NEON_KEYS:
        keys_r = [f"{key}-r{i}" for i in range(6)]
        keys_l = [f"{key}-l{i}" for i in range(6)]
        keys_r = [k for k in keys_r if k in idx]
        keys_l = [k for k in keys_l if k in idx]
        if not keys_r:
            # two-pose species (seahorse) and single-pose props
            keys_r = [k for k in (f"{key}-r0", f"{key}-r1") if k in idx]
            keys_l = [k for k in (f"{key}-l0", f"{key}-l1") if k in idx]
        if not keys_r:
            cand = [k for k in idx if k.startswith(key)]
            if not cand:
                print(f"  ! {key}: no frames")
                continue
            # snail/starfish/crab are single-orientation props
            frames = [from_rgba(scale_frame(to_rgba565(get(k)))) for k in sorted(cand, key=lambda s: idx[s][0])]
            packs.add(f"neon_{key}", frames, len(frames))
            continue
        frames = [from_rgba(scale_frame(to_rgba565(get(k)))) for k in keys_r]
        frames += [from_rgba(scale_frame(to_rgba565(get(k)))) for k in keys_l]
        packs.add(f"neon_{key}", frames, len(keys_r))


# --------------------------------------------------------------- bmp helper
def parse_bmp_pixels(path: Path) -> np.ndarray:
    d = path.read_bytes()
    off = struct.unpack_from("<I", d, 10)[0]
    w, h = struct.unpack_from("<ii", d, 18)
    stride = (w * 2 + 3) & ~3
    arr = np.frombuffer(d, dtype=np.uint8, count=stride * h, offset=off).reshape(h, stride)
    arr = arr[:, :w * 2].copy().view("<u2").reshape(h, w)
    return np.flipud(arr)   # bottom-up rows


def backdrop_array(img: Image.Image) -> np.ndarray:
    a = np.array(img.convert("RGB"))
    r = (a[:, :, 0].astype(np.uint16) >> 3) << 11
    g = (a[:, :, 1].astype(np.uint16) >> 2) << 5
    b = a[:, :, 2].astype(np.uint16) >> 3
    return (r | g | b).astype("<u2")


# ---------------------------------------------------------------- line art
# Character-art species, lifted verbatim from aquarium.lua.
LINE_SPECIES = {
    "large": [
        ["   /^^\\   ", "><(::o )> ", "   \\__/   "],
        ["   /^^\\   ", ">:(::o )> ", "   \\__/   "],
    ],
    "minnow": [["><-o>"], [">:-o>"]],
    "tetra": [["><:o>"], [">.:o>"]],
    "blue_dart": [[">)))\'>"]],
    "pink_tetra": [[">(')>"]],
    "x_tail": [
        ["/  /\\  ", "X<((o)>", "\\  \\/  "],
        ["/  /\\  ", "x<((o)>", "\\  \\/  "],
    ],
    "plume": [
        ["      \\:.   ", "\\;, ,;\\\\\\,  ", " \\\\;;:::::o>", " //;;:::::/ ", "/;'  '///'  "],
        ["      \\:.   ", " ;, ,;\\\\\\,  ", ">\\\\;;:::::o>", " //;;:::::/ ", " ;'  '///'  "],
    ],
}

LINE_COLORS = {
    "large": (255, 154, 81), "minnow": (255, 227, 119), "tetra": (106, 225, 171),
    "blue_dart": (0, 150, 255), "pink_tetra": (255, 158, 200),
    "x_tail": (255, 176, 119), "plume": (98, 219, 207), "jelly": (255, 193, 108),
}

GLYPH_W, GLYPH_H = 12, 18     # 1.5x of the original 8x12 cell


def line_frames(name, poses):
    try:
        font = ImageFont.truetype("/System/Library/Fonts/Menlo.ttc", 19)
    except Exception:
        font = ImageFont.load_default()
    out = []
    width = max(len(row) for p in poses for row in p)
    for pose in poses:
        img = Image.new("RGBA", (width * GLYPH_W, len(pose) * GLYPH_H), (0, 0, 0, 0))
        d = ImageDraw.Draw(img)
        color = LINE_COLORS.get(name, (200, 240, 255))
        for r, row in enumerate(pose):
            for c, ch in enumerate(row):
                if ch == " ":
                    continue
                # centre each glyph in its own 12x18 cell so the art keeps the
                # original fixed-pitch alignment
                l, t, rr, bb = d.textbbox((0, 0), ch, font=font)
                gw, gh = rr - l, bb - t
                d.text((c * GLYPH_W + (GLYPH_W - gw) / 2 - l,
                        r * GLYPH_H + (GLYPH_H - gh) / 2 - t),
                       ch, font=font, fill=color + (255,))
        out.append(from_rgba(img))
    return out


def bake_line(packs):
    print("[line-art]")
    for name, poses in LINE_SPECIES.items():
        frames = line_frames(name, poses)
        # three vertical bob phases so the art keeps the original wave motion
        wob = []
        for phase in (-2, 0, 2):
            for f in frames:
                wob.append(np.roll(f, phase, axis=0))
        packs.add(f"line_{name}", wob, len(wob))
    # jellyfish comes as 16 pre-rendered line frames
    frames = []
    for i in range(16):
        frames.append(from_rgba(scale_frame(to_rgba565(parse_bmp_pixels(PKG / "line" / f"j{i}.bmp")))))
    packs.add("line_jelly", frames, 16)


# ------------------------------------------------------------------- plants
def bake_plants(packs):
    """Neon kelp/coral are vector art in Lua; bake three pre-swung poses."""
    print("[plants]")
    W, H = 240, 320
    specs = [
        ("kelp", (86, 246, 168), 208, 3),
        ("coral", (255, 113, 187), 172, 3),
        ("weed", (98, 230, 206), 152, 3),
    ]
    for name, color, height, poses in specs:
        for pose in range(poses):
            img = Image.new("RGBA", (W, H), (0, 0, 0, 0))
            d = ImageDraw.Draw(img)
            pts = []
            sway = (pose - 1) * 16
            for i in range(0, 25):
                t = i / 24
                # 低频大摆 + 高频细颤：只留正弦会让水草像竖着的棍子
                x = (W / 2 + sway * t * t
                     + math.sin(t * 3.1 + pose * 1.5) * 26.0 * t
                     + math.sin(t * 8.5 + pose) * 6.0 * t)
                y = H - 6 - t * height
                pts.append((x, y))
            d.line(pts, fill=color + (255,), width=6, joint="curve")
            if name == "kelp":
                for i in range(3, 22, 3):
                    x, y = pts[i]
                    d.line([(x, y), (x + 10, y - 8), (x + 14, y - 20)],
                           fill=color + (255,), width=3)
            elif name == "coral":
                for i in range(4, 22, 4):
                    x, y = pts[i]
                    d.line([(x, y), (x + 14, y - 6), (x + 20, y - 14)],
                           fill=color + (255,), width=4)
            else:
                for i in range(3, 24, 2):
                    x, y = pts[i]
                    side = -1 if i % 4 else 1
                    d.line([(x, y), (x + side * 12, y - 7), (x + side * 16, y - 14)],
                           fill=color + (255,), width=3)
            box = img.getbbox()
            if box:
                img = img.crop(box)
            packs.add(f"plant_{name}{pose}", [from_rgba(img)], 1)


def write_preview(packs, path: Path):
    """Contact sheet of the first frame of every sprite, for eyeballing."""
    cols = 8
    cell = max(max(b[1], b[2]) for b in packs.blobs) + 8
    rows = (len(packs.blobs) + cols - 1) // cols
    sheet = Image.new("RGB", (cols * cell, rows * cell), (12, 18, 28))
    for i, (name, w, h, n, total, data) in enumerate(packs.blobs):
        arr = np.frombuffer(data[:w * h * 2], dtype="<u2").reshape(h, w)
        un = ((arr & 0xFF) << 8) | (arr >> 8)
        img = to_rgba565(un)
        x = (i % cols) * cell + (cell - w) // 2
        y = (i // cols) * cell + (cell - h) // 2
        sheet.paste(img, (x, y), img)
    sheet.save(path)
    print(f"  preview -> {path}")


# ------------------------------------------------------------------ thumbs
THUMB = 46


def add_thumbs(packs):
    """每个鱼种烘焙一张 40x40 缩略图，选鱼面板直接贴，运行时不做缩放。

    LVGL 的 rgb565 zoom 在小控件上既慢又糊；15 个格子的面板每帧都在，
    离线烘一次最省。
    """
    print("[thumbs]")
    for name, w, h, n, total, data in list(packs.blobs):
        if name.startswith("thumb_") or name.startswith("plant_"):
            continue
        arr = np.frombuffer(data[:w * h * 2], dtype="<u2").reshape(h, w)
        un = ((arr & 0xFF) << 8) | (arr >> 8)
        img = to_rgba565(un)
        img.thumbnail((THUMB - 6, THUMB - 6), Image.Resampling.LANCZOS)
        # LV_IMG_CF_TRUE_COLOR 没有 alpha，透明键 0 会显示成黑块；
        # 先在底板画一个深色圆，缩略图本身就带"图标底"
        canvas = Image.new("RGBA", (THUMB, THUMB), (0, 0, 0, 0))
        ImageDraw.Draw(canvas).ellipse((0, 0, THUMB - 1, THUMB - 1), fill=(20, 30, 42, 255))
        canvas.paste(img, ((THUMB - img.width) // 2, (THUMB - img.height) // 2), img)
        packs.blobs.append((f"thumb_{name}", THUMB, THUMB, 1, 1,
                            pack_frames([from_rgba(canvas)])[4]))


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    packs = SpritePacks()
    bake_chibi(packs)
    bake_espresso(packs)
    bake_neon(packs)
    bake_line(packs)
    bake_plants(packs)
    add_thumbs(packs)
    packs.write(OUT / "sprites.bin")
    write_preview(packs, Path("/tmp/aqua_preview.png"))


if __name__ == "__main__":
    main()
