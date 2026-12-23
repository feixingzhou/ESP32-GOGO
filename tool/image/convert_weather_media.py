#!/usr/bin/env python3
"""Build 230px-wide weather media files used by the LVGL home."""

from __future__ import annotations

import argparse
import re
import struct
import zlib
from pathlib import Path

from PIL import Image, ImageEnhance


WIDTH = 230
HEIGHT = 164
HEADER = b"R565" + struct.pack("<HHBBH", WIDTH, HEIGHT, 1, 0, 0)
ROOT = Path(__file__).resolve().parents[2]
MEDIA_DIR = ROOT / "data/weather"


def active_names() -> tuple[str, ...]:
    manifest = (ROOT / "components/ui/weather_variants.inc").read_text(encoding="utf-8")
    names = []
    for group, variants in re.findall(r"^WEATHER_GROUP\((\w+), ([0-9, ]+)\)$", manifest, re.M):
        names.extend(f"{group}_{photo}" if photo else group
                     for photo in map(int, variants.split(",")))
    if not names or len(set(names)) != len(names) or max(map(len, names)) >= 12:
        raise ValueError("Invalid weather photo manifest")
    return tuple(names)


def pack_refresh(names: tuple[str, ...], output: Path) -> None:
    """Bundle active variants so 16 MB boards can upgrade with only app-flash."""
    offset = 8 + 20 * len(names)
    table = bytearray(struct.pack("<4sI", b"WXPK", len(names)))
    payload = bytearray()
    for name in names:
        image = (MEDIA_DIR / f"{name}.r565").read_bytes()
        if image[:12] != HEADER or len(image) != 12 + WIDTH * HEIGHT * 2:
            raise ValueError(f"Unexpected R565 format: {name}")
        encoded = zlib.compress(image[12:], level=9)
        table.extend(struct.pack("<12sII", name.encode("ascii"), offset, len(encoded)))
        payload.extend(encoded)
        offset += len(encoded)
    output.write_bytes(table + payload)
    print(f"Packed {len(names)} weather variants ({offset} bytes)")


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
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("images", nargs="*", metavar="NAME=SOURCE",
                        help="Replace selected variants from individual photos")
    parser.add_argument("--pack", action="store_true", help="Package refreshed variants for 16 MB firmware")
    args = parser.parse_args()
    names = active_names()
    source_dir = Path(__file__).resolve().parent / "weather-source"
    sources = []
    for mapping in args.images:
        name, sep, path = mapping.partition("=")
        if not sep or name not in names or not path:
            parser.error(f"Expected a known weather variant and source path: {mapping}")
        sources.append((name, Path(path)))
    if not sources and not args.pack:
        sources = [(name, source_dir / f"{name}.png") for name in names
                   if (source_dir / f"{name}.png").is_file()]
        if not sources:
            parser.error("Provide NAME=SOURCE mappings or add named PNGs to weather-source.")
    for name, source_path in sources:
        with Image.open(source_path) as source:
            image = cover(source)
        output_path = MEDIA_DIR / f"{name}.r565"
        output_path.parent.mkdir(parents=True, exist_ok=True)
        output_path.write_bytes(HEADER + rgb565_le(image))
        print(f"Wrote {output_path.relative_to(ROOT)} ({output_path.stat().st_size} bytes)")
    if args.pack:
        pack_refresh(names, ROOT / "components/ui/weather_refresh.pack")


if __name__ == "__main__":
    main()
