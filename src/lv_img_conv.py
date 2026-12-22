#!/usr/bin/env python3
"""
lv_img_conv.py - Convert PNG/JPG/BMP... to LVGL v8 C arrays (lv_img_dsc_t).

Made for: LVGL v8, LV_COLOR_DEPTH=16, small SPI LCD (e.g. 240x280).

Requires:  pip install pillow numpy

Examples
--------
  # Resize to fit 240x280 (keep aspect ratio, never upscale) and output RGB565
  python lv_img_conv.py PO.jpg

  # Several files / a whole folder, output to ./out
  python lv_img_conv.py icons/ -o out --mode indexed4

  # Transparent PNG icon, 32 px wide, with alpha channel
  python lv_img_conv.py heart.png --width 32 --mode rgb565a

Modes (size for a WxH image)
----------------------------
  rgb565    W*H*2 bytes          best for photos / gradients
  rgb565a   W*H*3 bytes          RGB565 + 8-bit alpha (transparent icons)
  indexed8  W*H + 1024 bytes     256-color palette
  indexed4  W*H/2 + 64 bytes     16-color palette, ~1/4 of rgb565, good for
                                 logos / flat-color icons (opaque only)

Byte order
----------
  Default is big-endian RGB565, which matches CONFIG_LV_COLOR_16_SWAP=y
  (needed for SPI LCDs on Zephyr). Use --no-swap if LV_COLOR_16_SWAP is off.
  (indexed modes store a 32-bit palette, so they do not depend on this.)
"""

import argparse
import re
import sys
from pathlib import Path

import numpy as np
from PIL import Image

IMG_EXT = {".png", ".jpg", ".jpeg", ".bmp", ".gif", ".webp", ".tif", ".tiff"}


# --------------------------------------------------------------------------
# helpers
# --------------------------------------------------------------------------
def c_name(text: str) -> str:
    name = re.sub(r"[^0-9a-zA-Z_]", "_", text)
    if not name or name[0].isdigit():
        name = "_" + name
    return name


def parse_hex_color(s: str):
    s = s.lstrip("#")
    if len(s) != 6:
        raise argparse.ArgumentTypeError("color must look like ffffff")
    return tuple(int(s[i:i + 2], 16) for i in (0, 2, 4))


def rnd(x: float) -> int:
    """Round half up (Python's round() is banker's rounding)."""
    return max(1, int(x + 0.5))


def load_resized(path: Path, args) -> Image.Image:
    """Load image as RGBA and resize according to the options."""
    im = Image.open(path).convert("RGBA")
    w, h = im.size

    if args.width and args.height:
        new_w, new_h = args.width, args.height          # exact (may stretch)
    elif args.width:
        new_w, new_h = args.width, rnd(h * args.width / w)
    elif args.height:
        new_w, new_h = rnd(w * args.height / h), args.height
    else:
        fit_w, fit_h = args.fit
        scale = min(fit_w / w, fit_h / h)
        if scale > 1 and not args.upscale:
            scale = 1.0
        new_w, new_h = rnd(w * scale), rnd(h * scale)

    if (new_w, new_h) != (w, h):
        # Pillow premultiplies alpha internally for RGBA + LANCZOS
        im = im.resize((new_w, new_h), Image.LANCZOS)
    return im


def flatten(im: Image.Image, bg) -> np.ndarray:
    """RGBA -> RGB (uint8) by compositing on a background color."""
    base = Image.new("RGBA", im.size, bg + (255,))
    base.alpha_composite(im)
    return np.asarray(base.convert("RGB"))


def rgb565(rgb: np.ndarray) -> np.ndarray:
    a = rgb.astype(np.uint16)
    return ((a[..., 0] >> 3) << 11) | ((a[..., 1] >> 2) << 5) | (a[..., 2] >> 3)


def split_bytes(v: np.ndarray, swap: bool):
    hi = (v >> 8).astype(np.uint8)
    lo = (v & 0xFF).astype(np.uint8)
    return (hi, lo) if swap else (lo, hi)      # (first byte, second byte)


# --------------------------------------------------------------------------
# converters: each returns (data_bytes, cf_name, bytes_per_description)
# --------------------------------------------------------------------------
def conv_rgb565(im, args):
    rgb = flatten(im, args.bg)
    first, second = split_bytes(rgb565(rgb), args.swap)
    data = np.empty(first.size * 2, dtype=np.uint8)
    data[0::2] = first.reshape(-1)
    data[1::2] = second.reshape(-1)
    return data, "LV_IMG_CF_TRUE_COLOR"


def conv_rgb565a(im, args):
    arr = np.asarray(im)                         # RGBA
    first, second = split_bytes(rgb565(arr[..., :3]), args.swap)
    alpha = arr[..., 3]
    data = np.empty(first.size * 3, dtype=np.uint8)
    data[0::3] = first.reshape(-1)
    data[1::3] = second.reshape(-1)
    data[2::3] = alpha.reshape(-1)
    return data, "LV_IMG_CF_TRUE_COLOR_ALPHA"


def conv_indexed(im, args, colors):
    rgb = flatten(im, args.bg)
    pil = Image.fromarray(rgb, "RGB").quantize(
        colors=colors, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE
    )
    pal = pil.getpalette()[: colors * 3]
    pal += [0] * (colors * 3 - len(pal))
    # lv_color32_t byte order is B, G, R, A
    pal_bytes = bytearray()
    for i in range(colors):
        r, g, b = pal[3 * i: 3 * i + 3]
        pal_bytes += bytes((b, g, r, 0xFF))

    idx = np.asarray(pil, dtype=np.uint8)        # H x W
    h, w = idx.shape
    if colors == 256:
        pix = idx.reshape(-1)
        cf = "LV_IMG_CF_INDEXED_8BIT"
    else:                                        # 16 colors, 2 pixels per byte
        stride = (w + 1) // 2                    # each row is byte aligned
        padded = np.zeros((h, stride * 2), dtype=np.uint8)
        padded[:, :w] = idx
        pix = ((padded[:, 0::2] << 4) | padded[:, 1::2]).reshape(-1).astype(np.uint8)
        cf = "LV_IMG_CF_INDEXED_4BIT"
    data = np.concatenate([np.frombuffer(bytes(pal_bytes), dtype=np.uint8), pix])
    return data, cf


MODES = {
    "rgb565": conv_rgb565,
    "rgb565a": conv_rgb565a,
    "indexed8": lambda im, a: conv_indexed(im, a, 256),
    "indexed4": lambda im, a: conv_indexed(im, a, 16),
}


# --------------------------------------------------------------------------
# C file writer
# --------------------------------------------------------------------------
def write_c(path: Path, name: str, w: int, h: int, cf: str, data: np.ndarray, note: str):
    up = name.upper()
    rows = []
    for i in range(0, data.size, 16):
        rows.append("  " + ", ".join("0x%02x" % b for b in data[i:i + 16]) + ",")
    text = f"""#ifdef __has_include
    #if __has_include("lvgl.h")
        #ifndef LV_LVGL_H_INCLUDE_SIMPLE
            #define LV_LVGL_H_INCLUDE_SIMPLE
        #endif
    #endif
#endif

#if defined(LV_LVGL_H_INCLUDE_SIMPLE)
    #include "lvgl.h"
#else
    #include "lvgl/lvgl.h"
#endif

#ifndef LV_ATTRIBUTE_MEM_ALIGN
#define LV_ATTRIBUTE_MEM_ALIGN
#endif

#ifndef LV_ATTRIBUTE_IMG_{up}
#define LV_ATTRIBUTE_IMG_{up}
#endif

/* Generated by lv_img_conv.py - LVGL v8 - {note} */
const LV_ATTRIBUTE_MEM_ALIGN LV_ATTRIBUTE_LARGE_CONST LV_ATTRIBUTE_IMG_{up} uint8_t {name}_map[] = {{
{chr(10).join(rows)}
}};

const lv_img_dsc_t {name} = {{
  .header.cf = {cf},
  .header.always_zero = 0,
  .header.reserved = 0,
  .header.w = {w},
  .header.h = {h},
  .data_size = {data.size},
  .data = {name}_map,
}};
"""
    path.write_text(text, encoding="utf-8", newline="\n")


# --------------------------------------------------------------------------
def collect_inputs(items):
    files = []
    for it in items:
        p = Path(it)
        if p.is_dir():
            files += sorted(f for f in p.iterdir() if f.suffix.lower() in IMG_EXT)
        elif p.is_file():
            files.append(p)
        else:
            print(f"[skip] not found: {it}", file=sys.stderr)
    return files


def main():
    ap = argparse.ArgumentParser(
        description="Convert images to LVGL v8 C arrays (with resize / palette compression).",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=__doc__,
    )
    ap.add_argument("inputs", nargs="+", help="image files or folders")
    ap.add_argument("-o", "--outdir", default=None, help="output folder (default: next to the input)")
    ap.add_argument("-n", "--name", default=None, help="C variable name (single input only; default: file name)")
    ap.add_argument("-m", "--mode", choices=MODES, default="rgb565", help="output format (default rgb565)")
    ap.add_argument("--fit", default="240x280", help="fit inside WxH, keep aspect, no upscale (default 240x280)")
    ap.add_argument("--width", type=int, help="force width (height follows unless --height is given)")
    ap.add_argument("--height", type=int, help="force height")
    ap.add_argument("--upscale", action="store_true", help="allow enlarging when using --fit")
    ap.add_argument("--no-swap", dest="swap", action="store_false",
                    help="little-endian RGB565 (use only if CONFIG_LV_COLOR_16_SWAP is NOT set)")
    ap.add_argument("--bg", type=parse_hex_color, default=(255, 255, 255),
                    help="background (hex, default ffffff) used when flattening transparency")
    args = ap.parse_args()

    m = re.fullmatch(r"(\d+)x(\d+)", args.fit.lower())
    if not m:
        ap.error("--fit must look like 240x280")
    args.fit = (int(m.group(1)), int(m.group(2)))

    files = collect_inputs(args.inputs)
    if not files:
        ap.error("no input images found")
    if args.name and len(files) > 1:
        ap.error("--name can only be used with a single input")

    total = 0
    for f in files:
        name = c_name(args.name or f.stem)
        im = load_resized(f, args)
        data, cf = MODES[args.mode](im, args)
        outdir = Path(args.outdir) if args.outdir else f.parent
        outdir.mkdir(parents=True, exist_ok=True)
        out = outdir / f"{name}.c"
        endian = "big-endian (LV_COLOR_16_SWAP=y)" if args.swap else "little-endian"
        note = f"{args.mode}, {endian}" if args.mode.startswith("rgb") else args.mode
        write_c(out, name, im.width, im.height, cf, data, note)
        total += data.size
        print(f"{f.name} -> {out}  {im.width}x{im.height}  {args.mode}  {data.size} bytes ({data.size / 1024:.1f} KB)")
        print(f"    LV_IMG_DECLARE({name});")

    print(f"total image data in flash: {total} bytes ({total / 1024:.1f} KB)")


if __name__ == "__main__":
    main()
