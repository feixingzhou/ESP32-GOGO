#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""批量把脚本所在文件夹里的图片转成 JKBMS 开发板可直接显示的 R565 图片。

开发板（ST7789 240x320）的图片相册只认两种文件：
  * .r565   —— 12 字节头 + RGB565 像素（本脚本默认输出）
  * .rgb565 —— 纯裸 RGB565 像素，无头（加 --raw 时输出）

像素编码与固件 image_app.cpp / display.cpp 的 rgb565() 完全一致：
  16 位小端，低字节在前； R 取高 5 位、G 取高 6 位、B 取高 5 位。

用法（最常用：把脚本丢进图片文件夹，双击/运行即可）：
    python batch_to_r565.py

只处理脚本所在目录下的图片（jpg/png/webp/gif/bmp/tif ...），
自动等比裁剪成 240x320（cover 模式，不变形），输出同名 .r565 兄弟文件。

可选参数：
    --src DIR      指定输入目录（默认=脚本所在目录）
    --out DIR      指定输出目录（默认=与源文件同目录）
    --mode MODE    cover（默认，填满并居中裁剪）/ contain（留黑边）/ stretch（拉伸变形）
    --raw          输出裸 .rgb565（无 12 字节头）
    --force        覆盖已存在的输出文件
    --recursive    递归处理子目录
    --quiet        不打印每个文件的处理信息

依赖：Pillow  (pip install Pillow)
"""

from __future__ import annotations

import argparse
import struct
import sys
from pathlib import Path

try:
    from PIL import Image, ImageOps
except ImportError:
    sys.stderr.write(
        "缺少依赖 Pillow，请先安装：\n"
        "    python -m pip install Pillow\n"
    )
    raise SystemExit(2)


# 开发板屏幕固定分辨率，不要改——image_app.cpp::readImageGeometry
# 仅接受 width<=240 && height<=320，且整屏为 240x320。
WIDTH = 240
HEIGHT = 320
R565_HEADER_SIZE = 12
R565_VERSION = 1

# 当作“图片”处理的扩展名（小写）。注意 .r565/.rgb565 不在其中，
# 不会把已生成的产物再次当作输入。
IMAGE_EXTS = {
    ".jpg", ".jpeg", ".png", ".bmp", ".gif", ".webp",
    ".tif", ".tiff", ".ppm", ".pgm", ".pbm", ".tga", ".ico",
}


def prepare(image: Image.Image, mode: str) -> Image.Image:
    """把任意图片转成 240x320 的 RGB 位图，按 mode 决定填充方式。"""
    # 先按 EXIF 方向摆正（手机拍的照片常常需要）
    image = ImageOps.exif_transpose(image)
    image = image.convert("RGB")
    iw, ih = image.size

    if mode == "contain":
        image.thumbnail((WIDTH, HEIGHT), Image.Resampling.LANCZOS)
        canvas = Image.new("RGB", (WIDTH, HEIGHT), "black")
        canvas.paste(image, ((WIDTH - image.width) // 2,
                             (HEIGHT - image.height) // 2))
        return canvas

    if mode == "stretch":
        return image.resize((WIDTH, HEIGHT), Image.Resampling.LANCZOS)

    # cover（默认）：等比放大到至少铺满，再居中裁剪，不变形
    scale = max(WIDTH / iw, HEIGHT / ih)
    rw, rh = max(WIDTH, round(iw * scale)), max(HEIGHT, round(ih * scale))
    resized = image.resize((rw, rh), Image.Resampling.LANCZOS)
    left = (rw - WIDTH) // 2
    top = (rh - HEIGHT) // 2
    return resized.crop((left, top, left + WIDTH, top + HEIGHT))


def encode_rgb565_le(image: Image.Image) -> bytes:
    """把 RGB 位图编码为 RGB565 小端字节流（低字节在前）。"""
    w, h = image.size
    raw = image.tobytes()  # 交错 RGB 字节，比 getdata() 更快
    out = bytearray(w * h * 2)
    for i in range(w * h):
        j = i * 3
        r, g, b = raw[j], raw[j + 1], raw[j + 2]
        value = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)
        out[2 * i] = value & 0xFF
        out[2 * i + 1] = (value >> 8) & 0xFF
    return bytes(out)


def build_r565(image: Image.Image) -> bytes:
    """生成带 12 字节头的 R565 v1 文件（开发板 image_app.cpp 可识别）。"""
    pixels = encode_rgb565_le(image)
    header = b"R565" + struct.pack("<HHBBH", WIDTH, HEIGHT, R565_VERSION, 0, 0)
    return header + pixels


def iter_images(src: Path, recursive: bool):
    if recursive:
        it = src.rglob("*")
    else:
        it = src.glob("*")
    for p in it:
        if p.is_file() and p.suffix.lower() in IMAGE_EXTS:
            yield p


def main() -> None:
    parser = argparse.ArgumentParser(
        description="批量把图片转成 JKBMS 开发板(ST7789 240x320)可显示的 R565 格式",
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    parser.add_argument("--src", type=Path, default=None,
                        help="输入目录（默认=脚本所在目录）")
    parser.add_argument("--out", type=Path, default=None,
                        help="输出目录（默认=与源文件同目录）")
    parser.add_argument("--mode", choices=("cover", "contain", "stretch"),
                        default="cover",
                        help="cover=填满居中裁剪(默认), contain=留黑边, stretch=拉伸")
    parser.add_argument("--raw", action="store_true",
                        help="输出裸 .rgb565（无 12 字节头）")
    parser.add_argument("--force", action="store_true",
                        help="覆盖已存在的输出文件")
    parser.add_argument("--recursive", action="store_true",
                        help="递归处理子目录")
    parser.add_argument("--quiet", action="store_true",
                        help="不打印每个文件的处理信息")
    args = parser.parse_args()

    # 打包成 exe 后 __file__ 指向临时解压目录，必须用 exe 所在目录作为“脚本所在目录”
    base_dir = (Path(sys.executable).resolve().parent
                if getattr(sys, "frozen", False)
                else Path(__file__).resolve().parent)
    src_dir = args.src.resolve() if args.src else base_dir
    if not src_dir.is_dir():
        sys.stderr.write(f"输入目录不存在：{src_dir}\n")
        raise SystemExit(1)

    out_dir = args.out.resolve() if args.out else None
    ext = ".rgb565" if args.raw else ".r565"
    if out_dir:
        out_dir.mkdir(parents=True, exist_ok=True)

    images = list(iter_images(src_dir, args.recursive))
    if not images:
        print(f"在 {src_dir} 没有找到可处理的图片。")
        return

    done = 0
    skipped = 0
    failed = 0
    for path in images:
        target = (out_dir or path.parent) / (path.stem + ext)
        if target.exists() and not args.force:
            skipped += 1
            if not args.quiet:
                print(f"[跳过] 已存在 {target.name}（用 --force 覆盖）")
            continue
        try:
            with Image.open(path) as src_img:
                prepared = prepare(src_img, args.mode)
            data = prepared.tobytes() if args.raw else build_r565(prepared)
            if args.raw:
                # 裸格式仅允许整屏尺寸
                if prepared.size != (WIDTH, HEIGHT):
                    raise ValueError("裸格式必须是 240x320")
                data = encode_rgb565_le(prepared)
            target.write_bytes(data)
            done += 1
            if not args.quiet:
                print(f"[完成] {path.name} -> {target.name} "
                      f"({target.stat().st_size} 字节)")
        except Exception as exc:  # noqa: BLE001 - 单文件失败不应中断整批
            failed += 1
            print(f"[失败] {path.name}: {exc}", file=sys.stderr)

    print(f"\n完成：成功 {done} 张，跳过 {skipped} 张，失败 {failed} 张。"
          f"输出格式={'rgb565(裸)' if args.raw else 'r565(v1)'}，"
          f"尺寸={WIDTH}x{HEIGHT}。")

    # 打包成 exe 后从文件管理器双击运行，运行完窗口会立即关闭；
    # 此时暂停一下，让用户能看到转换结果再关。
    if getattr(sys, "frozen", False):
        input("\n按回车退出...")


if __name__ == "__main__":
    main()
