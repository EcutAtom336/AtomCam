#!/usr/bin/env python3
"""Create a versioned, fixed-cell A4 fallback font for the internal disk."""
import argparse
from pathlib import Path

from fontTools.ttLib import TTFont
from PIL import Image, ImageDraw, ImageFont


def cell(font, char):
    size = font.size
    image = Image.new('L', (size, size))
    left, top, right, bottom = font.getbbox(char, anchor='ms')
    x = max(-left, min(size // 2, size - right))
    y = max(-top, min(round(size * .86), size - bottom))
    ImageDraw.Draw(image).text((x, y), char, font=font, fill=255, anchor='ms')
    data = image.tobytes()
    return bytes((a & 240) | (b >> 4) for a, b in zip(data[::2], data[1::2]))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('font', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--chars', help='optional subset, e.g. for a quick test')
    args = parser.parse_args()
    if args.output.resolve() == args.font.resolve():
        parser.error('output must differ from font')
    with TTFont(args.font) as source:
        codes = {c for c in source.getBestCmap() if 0xA0 <= c < 0xFFFF and not 0xD800 <= c <= 0xF8FF}
    if args.chars is not None:
        codes &= set(map(ord, args.chars))
    if not codes:
        parser.error('no supported characters')
    fonts = [ImageFont.truetype(str(args.font), n, layout_engine=ImageFont.Layout.BASIC)
             for n in (12, 14, 16, 18, 20)]
    bits = bytearray(8192)
    for code in codes:
        bits[code // 8] |= 1 << (code % 8)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with args.output.open('wb') as out:
        out.write(b'ACFONT01')
        out.write(bits)
        for code in sorted(codes):
            for font in fonts:
                out.write(cell(font, chr(code)))
    print(f'{args.output}: {len(codes)} characters, {args.output.stat().st_size} bytes')


if __name__ == '__main__':
    main()
