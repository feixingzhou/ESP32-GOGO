#!/usr/bin/env python3
"""Verify that every static device-UI glyph exists in both active font paths."""

from __future__ import annotations

import re
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
LVGL_UI_SOURCES = (
    ROOT / "components" / "ui" / "app_ui.cpp",
    ROOT / "components" / "ui" / "ui_clock.cpp",
    ROOT / "components" / "ui" / "ui_bms.cpp",
    ROOT / "components" / "ui" / "ui_landscape.cpp",
    ROOT / "components" / "ui" / "ui_bambu.cpp",
    ROOT / "main" / "main.cpp",
)
LVGL_FONTS = (
    ROOT / "components" / "ui" / "fonts" / "lv_font_jkbms_12.c",
    ROOT / "components" / "ui" / "fonts" / "lv_font_jkbms_16.c",
)
NUMERIC_FONT = ROOT / "components" / "ui" / "fonts" / "lv_font_manrope_numeric.c"
NUMERIC_REQUIRED = set("%+-.0123456789:°")


def string_chars(paths: tuple[Path, ...]) -> set[str]:
    chars: set[str] = set()
    pattern = re.compile(r'"(?:\\.|[^"\\])*"', re.DOTALL)
    for path in paths:
        for token in pattern.findall(path.read_text(encoding="utf-8")):
            chars.update(char for char in token[1:-1] if ord(char) >= 0x80)
    return chars


def lvgl_chars(path: Path) -> set[str]:
    text = path.read_text(encoding="utf-8")
    chars = {chr(codepoint) for codepoint in range(32, 127)}
    chars.update(chr(int(value, 16)) for value in re.findall(r"/\* U\+([0-9A-Fa-f]+)", text))
    return chars


def numeric_chars() -> set[str]:
    text = NUMERIC_FONT.read_text(encoding="utf-8")
    return set(re.findall(r"/\* (.) \*/", text))


def report(name: str, required: set[str], available: set[str]) -> bool:
    missing = sorted(required - available, key=ord)
    print(f"{name}: required={len(required)} available={len(available)} missing={len(missing)}")
    if missing:
        print("  missing:", "".join(missing))
        print("  codepoints:", " ".join(f"U+{ord(char):04X}" for char in missing))
    return not missing


def main() -> None:
    required = string_chars(LVGL_UI_SOURCES)
    print("Static device UI glyphs:", "".join(sorted(required, key=ord)))
    lvgl_ok = True
    for path in LVGL_FONTS:
        size = path.stem.rsplit("_", 1)[-1]
        lvgl_ok &= report(f"Project LVGL {size} px font", required, lvgl_chars(path))

    numeric_ok = report("Manrope numeric font", NUMERIC_REQUIRED, numeric_chars())
    if not (lvgl_ok and numeric_ok):
        raise SystemExit(1)


if __name__ == "__main__":
    main()
