#!/usr/bin/env python3
"""Convert JPEG/PNG/etc. into the dashboard's compact R565 v1 format."""

from __future__ import annotations

import argparse
import struct
from pathlib import Path

from PIL import Image


WIDTH = 240
HEIGHT = 320


def prepare(image: Image.Image, mode: str) -> Image.Image:
    image = image.convert("RGB")
    if mode == "contain":
        image.thumbnail((WIDTH, HEIGHT), Image.Resampling.LANCZOS)
        canvas = Image.new("RGB", (WIDTH, HEIGHT), "black")
        canvas.paste(image, ((WIDTH - image.width) // 2,
                             (HEIGHT - image.height) // 2))
        return canvas

    scale = max(WIDTH / image.width, HEIGHT / image.height)
    resized = image.resize((round(image.width * scale),
                            round(image.height * scale)),
                           Image.Resampling.LANCZOS)
    left = (resized.width - WIDTH) // 2
    top = (resized.height - HEIGHT) // 2
    return resized.crop((left, top, left + WIDTH, top + HEIGHT))


def encode_rgb565_le(image: Image.Image) -> bytes:
    output = bytearray()
    pixels = (image.get_flattened_data()
              if hasattr(image, "get_flattened_data") else image.getdata())
    for r, g, b in pixels:
        value = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)
        output.extend(struct.pack("<H", value))
    return bytes(output)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("input", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--mode", choices=("cover", "contain"), default="cover",
                        help="cover crops to fill; contain adds black bars")
    args = parser.parse_args()

    with Image.open(args.input) as source:
        image = prepare(source, args.mode)

    # R565 v1: magic, width LE, height LE, version, flags, reserved.
    header = b"R565" + struct.pack("<HHBBH", WIDTH, HEIGHT, 1, 0, 0)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(header + encode_rgb565_le(image))
    print(f"Wrote {args.output} ({args.output.stat().st_size} bytes, {WIDTH}x{HEIGHT})")


if __name__ == "__main__":
    main()
