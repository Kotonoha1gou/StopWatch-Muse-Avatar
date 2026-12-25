#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Make two private StopWatch image headers locally. No network or device access."""
import argparse
import math
import os
from pathlib import Path
from urllib.parse import urlsplit

from PIL import Image, ImageDraw, ImageOps
import robot
from reportlab.graphics.barcode import qrencoder as qr

SIDE = 64
LIMIT = 112
DEFAULT_URL = "https://example.org/"
SPRITES = "sakuramochi_sprites.h"
BADGES = "badge_data.h"


def group(name, count=3):
    return tuple(f"{name}_f{i}" for i in range(count))


POSES = (*group("idle"), "blink_half", "blink_closed",
         "boot_closed", "boot_half", "boot_open",
         *group("listen"), *group("think"),
         *group("speak_a"), *group("speak_i"), *group("speak_u"), *group("speak_e"),
         *group("error", 4), *group("happy"), *group("spin", 8))


def sample():
    return robot.frame("idle_f0")


def picture(path, badge=False):
    formats = ("PNG", "JPEG", "WEBP") if badge else ("PNG",)
    with Image.open(path, formats=formats) as src:
        if getattr(src, "is_animated", False):
            raise ValueError("静止画を指定してください。")
        if not badge and src.mode not in ("RGB", "RGBA"):
            raise ValueError("アバターと各コマは RGB または RGBA の PNG を使用してください。")
        im = ImageOps.exif_transpose(src).convert("RGBA")
    if im.getchannel("A").getextrema()[1] < 128:
        raise ValueError("不透明な画素のある画像を指定してください。")
    return im


def fit(im, extent, *, diagonal=False):
    size = math.hypot(*im.size) if diagonal else max(im.size)
    dims = tuple(max(1, round(n * extent / size)) for n in im.size)
    return im.resize(dims, Image.Resampling.LANCZOS)


def centre(canvas, im, dx=0, dy=0):
    pos = ((canvas.width-im.width)//2 + dx, (canvas.height-im.height)//2 + dy)
    canvas.alpha_composite(im, dest=pos)


def heart(canvas, x, y):
    pattern = ("0110110", "1111111", "1111111", "0111110", "0011100", "0001000")
    draw = ImageDraw.Draw(canvas)
    for row, line in enumerate(pattern):
        for col, bit in enumerate(line):
            if bit == "1":
                draw.point((x+col, y+row), "#ff548c")


def pose_image(base, pose, override=None):
    canvas = Image.new("RGBA", (SIDE, SIDE))
    if override is not None:
        centre(canvas, fit(override, SIDE))
        return canvas
    if base is None:
        return robot.frame(pose)
    state, _, phase = pose.rpartition("_f")
    i = int(phase) if state else 0
    dx = dy = angle = 0
    size = 54
    if state == "spin":
        centre(canvas, fit(base, 58, diagonal=True))
        return canvas.rotate(-45*i, resample=Image.Resampling.BICUBIC)
    if state == "idle":
        dy = (0, -1, 0)[i]
    elif state == "listen":
        angle, dy = (0, -5, -3)[i], (0, -1, -2)[i]
    elif state == "think":
        angle, dx = (4, 0, -4)[i], (-1, 0, 1)[i]
    elif state.startswith("speak_"):
        dy = {"a": -4, "i": -2, "u": 0, "e": -2}[state[-1]] + (0, 1, 0)[i]
        dx = (-1, 0, 1)[i]
    elif state == "error":
        dx = (-2, 1, -1, 2)[i]
    elif state == "happy":
        size, dy = 48, (4, 1, 3)[i]
        heart(canvas, 1, (4, 1, 3)[i])
        heart(canvas, 56, (1, 4, 2)[i])
    elif pose in ("blink_half", "blink_closed", "boot_closed", "boot_half"):
        dy = 2 if pose.endswith("closed") else 1
        size -= dy
    centre(canvas, fit(base, size), dx, dy)
    return canvas.rotate(angle, resample=Image.Resampling.BICUBIC) if angle else canvas


def rgb565(r, g, b):
    return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)


def indexed(im):
    # Quantise visible pixels only. Semi-transparent edges become a 1-bit mask.
    rgba = im.tobytes()
    visible = [k for k in range(0, len(rgba), 4) if rgba[k+3] >= 128]
    if not visible:
        raise ValueError("縮小後に不透明な画素が残りません。透明な余白を小さくしてください。")
    rgb = b"".join(rgba[k:k+3] for k in visible)
    palette = Image.frombytes("RGB", (len(visible), 1), rgb).quantize(
        colors=LIMIT, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE)
    colors = palette.convert("RGB").tobytes()
    table, pixels = {}, bytearray(SIDE*SIDE)
    for k, offset in enumerate(visible):
        color = rgb565(*colors[k*3:k*3+3])
        pixels[offset//4] = table.setdefault(color, len(table)+1)
    return tuple(table), pixels


def array(name, vals, bits, count):
    fmt = "0x%04x" if bits == 16 else "%d"
    rows = ["    " + ",".join(fmt % v for v in vals[i:i+16]) + ","
            for i in range(0, len(vals), 16)]
    return f"static const uint{bits}_t {name}[{count}] = {{\n" + "\n".join(rows) + "\n};\n"


HEADER = """/* Generated locally. The pixels may contain personal material. */
#pragma once
#include <stdint.h>
"""


def sprites(base, folder):
    overrides = {}
    if folder is not None:
        if not folder.is_dir():
            raise ValueError("--frames は PNG のフォルダーを指定してください。")
        for path in folder.iterdir():
            if path.suffix.lower() == ".png":
                if path.name not in {f"{pose}.png" for pose in POSES}:
                    raise ValueError("コマ名が違います。--list-frames で確認してください。")
                overrides[path.stem] = path
        if not overrides:
            raise ValueError("--frames に個別 PNG がありません。")
    lines = [HEADER, "#define CUSTOM_PORTRAIT 1", """
typedef struct {
    const uint16_t *palette;
    const uint8_t *pixels;
    uint8_t palette_count;
} sakura_frame_t;

enum {"""]
    lines.extend(f"    SAK_FR_{pose.upper()}," for pose in POSES)
    lines.extend(["    SAK_FR_COUNT", "};"])
    entries = []
    for pose in POSES:
        manual = picture(overrides[pose]) if pose in overrides else None
        colors, pixels = indexed(pose_image(base, pose, manual))
        lines.append(array("sak_pal_"+pose, colors, 16, len(colors)))
        lines.append(array("sak_px_"+pose, pixels, 8, SIDE*SIDE))
        entries.append(f"    {{ sak_pal_{pose}, sak_px_{pose}, {len(colors)} }},")
    lines.append("static const sakura_frame_t SAKURA_FRAMES[SAK_FR_COUNT] = {")
    return "\n".join(lines + entries + ["};", ""])


def modules(url):
    if any(c.isspace() or ord(c) < 32 or ord(c) == 127 for c in url) or "\\" in url:
        raise ValueError("URL に空白や制御文字は使えません。")
    parts = urlsplit(url)
    if parts.scheme not in ("https", "http") or not parts.hostname or parts.username is not None:
        raise ValueError("認証情報を含まない http または https の URL を指定してください。")
    if parts.port == 0:
        raise ValueError("URL のポート番号を確認してください。")
    data = url.encode("utf-8")
    if len(data) > 106:
        raise ValueError("URL は UTF-8 で 106 バイト以内にしてください。")
    # Version 5 has 37 modules. Four white modules on each side give 45.
    level = qr.QRErrorCorrectLevel.M if len(data) <= 84 else qr.QRErrorCorrectLevel.L
    code = qr.QRCode(5, level)
    code.addData(qr.QR8bitByte(data))
    code.make()
    pixels = bytearray(45*45)
    for y, row in enumerate(code.modules):
        for x, black in enumerate(row):
            pixels[(y+4)*45+x+4] = int(bool(black))
    return pixels


def badges(photo, url):
    grid = modules(url)
    canvas = Image.new("RGBA", (256, 256), "#18243e")
    draw = ImageDraw.Draw(canvas)
    draw.ellipse((4, 4, 251, 251), fill="#263957", outline="#5ac5c5", width=3)
    centre(canvas, fit(photo, 238, diagonal=True))
    rgb = canvas.convert("RGB").tobytes()
    pixels = [rgb565(*rgb[i:i+3]) for i in range(0, len(rgb), 3)]
    return HEADER + array("bird_rgb", pixels, 16, "256*256") + array("link_modules", grid, 8, "45*45")


def main(argv=None):
    parser = argparse.ArgumentParser(description="StopWatch のアバターと名札の C ヘッダーをローカルで生成します。")
    parser.add_argument("--avatar", type=Path, help="RGB/RGBA PNG 1枚。省略時は見本ロボット")
    parser.add_argument("--frames", type=Path, help="任意の個別 PNG を置いたフォルダー")
    parser.add_argument("--badge", type=Path, help="名札用の写真。省略時はアバター")
    parser.add_argument("--url", default=DEFAULT_URL, help="QR のリンク。省略時は https://example.org/")
    parser.add_argument("--out", type=Path, help="生成先の新規フォルダー")
    parser.add_argument("--list-frames", action="store_true", help="個別 PNG のファイル名を列挙して終了")
    args = parser.parse_args(argv)
    if args.list_frames:
        print("\n".join(p + ".png" for p in POSES))
        return
    if args.out is None:
        parser.error("保存先の新規フォルダーを --out で指定してください。")
    try:
        if os.path.lexists(args.out):
            raise ValueError("--out は未作成のフォルダーを指定してください。")
        base = picture(args.avatar) if args.avatar else None
        badge = badges(picture(args.badge, True) if args.badge else (base if base is not None else sample()), args.url)
        header = sprites(base, args.frames)
        args.out.mkdir(mode=0o700)
        for name, content in ((".gitignore", "*\n"), (SPRITES, header), (BADGES, badge)):
            with (args.out/name).open("x", encoding="ascii") as fp:
                fp.write(content)
    except (OSError, ValueError, Image.DecompressionBombError) as error:
        parser.error(str(error))
    print(f"{SPRITES} と {BADGES} を生成しました。")


if __name__ == "__main__":
    main()
