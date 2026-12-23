#!/usr/bin/env python3
"""Generate the compact LVGL 12/16 px CJK fonts used by the device UI.

Only non-ASCII glyphs referenced by the real LVGL/device screens are embedded.
ASCII falls back to LVGL's Montserrat 16.  Keeping generation in the repository
makes missing-glyph checks deterministic and avoids the very incomplete generic
LVGL CJK subset.  The emitted C is produced by LVGL's official ``lv_font_conv``
tool, pinned to uncompressed glyphs because this firmware disables
``LV_USE_FONT_COMPRESSED`` to save RAM.
"""

from __future__ import annotations

import re
import shutil
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TOOL_DIR = Path(__file__).resolve().parent
FONT_PATH = TOOL_DIR / "fonts" / "Alibaba-PuHuiTi-Regular.ttf"
OUTPUT_PATTERN = "lv_font_jkbms_{size}.c"
SOURCES = (
    ROOT / "components" / "ui" / "app_ui.cpp",
    ROOT / "components" / "ui" / "ui_clock.cpp",
    ROOT / "components" / "ui" / "ui_bms.cpp",
    ROOT / "components" / "ui" / "ui_landscape.cpp",
    ROOT / "components" / "ui" / "ui_bambu.cpp",
    ROOT / "main" / "main.cpp",
)
EXTRA_GLYPHS = (
    "按拔败板保备闭编标表并不部操册查差尝常车称成程池持充冲出串次存打待单当到地等点电丁定丢动读度短断二返放分复改高隔更功供固关管海航号和后护画缓恢回击机集辑家间监检建键接解近进精静就据距卡开靠颗可空控口块蓝览离里理立连亮量浏流六路率码满美门密眠面描秒名目幕能配偏片屏期启器前请区取全确热认日容入若三扫厦上设剩失时实市试刷手授数双瞬四搜速索体庭头图退完卫未位无五析细下现相详向效校协芯新信星行休修需绪续选压牙验页一仪移已义议异应用由有余域在载暂脏择张长找整正帧知执址志智置中钟重自总最作"
)

# These characters can occur in the dynamic location label. Unknown district
# names are checked at runtime and fall back to the cached default location.
DYNAMIC_LOCATION_BASE = "省市区县自治州盟旗镇乡街道特别行政当前位置"
PRINT_JOB_GLYPHS = "壳架螺钉螺丝盖夹轴孔齿轮盒托垫销棱柱锥杯瓶挂钩挂绳扣锁摆饰模胚赠礼"
# Printer nicknames are received from the cloud at runtime.
PRINTER_NAME_GLYPHS = "牛马"
FONT_SIZES = (12, 16)


def required_chars() -> list[str]:
    chars = set(DYNAMIC_LOCATION_BASE + PRINT_JOB_GLYPHS + PRINTER_NAME_GLYPHS + EXTRA_GLYPHS + "°℃Δ")
    string_re = re.compile(r'"(?:\\.|[^"\\])*"', re.DOTALL)
    for path in SOURCES:
        for token in string_re.findall(path.read_text(encoding="utf-8")):
            chars.update(char for char in token[1:-1] if ord(char) >= 0x80)
    return sorted(chars, key=ord)


def main() -> None:
    converter = TOOL_DIR / "node_modules" / "lv_font_conv" / "lv_font_conv.js"
    node = shutil.which("node")
    if node is None:
        candidate = Path("C:/Program Files/nodejs/node.exe")
        node = str(candidate) if candidate.exists() else None
    if node is None or not converter.exists():
        raise SystemExit(
            "LVGL official converter is unavailable. Install it with: "
            "npm install --prefix tool/font --no-save lv_font_conv"
        )

    symbols = "".join(required_chars())
    for font_size in FONT_SIZES:
        output = ROOT / "components" / "ui" / "fonts" / OUTPUT_PATTERN.format(size=font_size)
        subprocess.run([
            node, str(converter), "--bpp", "4", "--format", "lvgl",
            "--no-compress", "--font", str(FONT_PATH), "--range", "0x20-0x7e",
            "--symbols", symbols, "--lv-include", "lvgl.h", "--size", str(font_size),
            "--lv-font-name", f"lv_font_jkbms_{font_size}", "-o", str(output),
        ], check=True)
        print(f"Generated {output.relative_to(ROOT)} with official lv_font_conv ({len(symbols)} CJK glyphs)")


if __name__ == "__main__":
    main()
