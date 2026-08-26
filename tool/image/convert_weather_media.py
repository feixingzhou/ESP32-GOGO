#!/usr/bin/env python3
"""Build 230px-wide weather media files used by the LVGL home."""

from __future__ import annotations

import struct
from pathlib import Path

from PIL import Image, ImageEnhance


WIDTH = 230
HEIGHT = 164
NAMES = (
    "sunny", "cloudy", "rain", "thunder", "fog", "snow",
    "sunny_1", "sunny_2", "sunny_3", "cloudy_1", "cloudy_2",
    "rain_1", "rain_2", "thunder_1", "thunder_2", "fog_1", "fog_2",
    "snow_1",
)


def cover(source: Image.Image) -> Image.Image:
    image = source.convert("RGB")
    scale = max(WIDTH / image.width, HEIGHT / image.height)
    size = (round(image.width * scale), round(image.height * scale))
    resized = image.resize(size, Image.Resampling.LANCZOS)
    left = (resized.width - WIDTH) // 2
    top = (resized.height - HEIGHT) // 2
    image = resized.crop((left, top, left + WIDTH, top + HEIGHT))
    return ImageEnhance.Brightness(image).enhance(0.90)


def rgb565_le(image: Image.Image) -> bytes:
    output = bytearray(WIDTH * HEIGHT * 2)
    offset = 0
    pixels = (image.get_flattened_data()
              if hasattr(image, "get_flattened_data") else image.getdata())
    for red, green, blue in pixels:
        value = ((red & 0xF8) << 8) | ((green & 0xFC) << 3) | (blue >> 3)
        struct.pack_into("<H", output, offset, value)
        offset += 2
    return bytes(output)


def main() -> None:
    root = Path(__file__).resolve().parents[2]
    source_dir = Path(__file__).resolve().parent / "weather-source"
    output_dir = root / "data" / "weather"
    output_dir.mkdir(parents=True, exist_ok=True)
    header = b"R565" + struct.pack("<HHBBH", WIDTH, HEIGHT, 1, 0, 0)
    for name in NAMES:
        source_path = source_dir / f"{name}.png"
        with Image.open(source_path) as source:
            image = cover(source)
        output_path = output_dir / f"{name}.r565"
        output_path.write_bytes(header + rgb565_le(image))
        print(f"Wrote {output_path.relative_to(root)} ({output_path.stat().st_size} bytes)")


if __name__ == "__main__":
    main()
