#!/usr/bin/env python3
"""Extract the photographed mushrooms and trace lavender SVG variants.

Requires Pillow. Run from any directory: python3 tools/art/mushrooms.py
"""
from collections import defaultdict
from pathlib import Path
from PIL import Image, ImageDraw, ImageFilter, ImageOps

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / 'assets/source/mushrooms.png'
OUT = ROOT / 'assets'
PALETTE = ['#30213f', '#443054', '#59406c', '#705285', '#87669b',
           '#9e7bb0', '#b493c1', '#c9acd2', '#dcc6e2', '#eddef0']
TOON = ['#392744', '#5c416c', '#806193', '#a789b8', '#cfb4d8']
# Manually selected boundaries in source image coordinates.
CAP_LEFT = [(94,135),(98,127),(108,124),(119,125),(129,123),(140,128),(151,132),(160,137),(169,145),(177,151),(185,159),(192,165),(198,164),(205,153),(209,139),(216,130),(225,126),(237,127),(248,128),(259,132),(270,137),(280,143),(287,152),(291,164),(294,175),(300,184),(305,193),(311,203),(316,214),(322,225),(325,237),(320,249),(310,258),(300,267),(287,275),(272,282),(257,289),(242,294),(229,297),(214,300),(199,302),(184,301),(170,296),(158,292),(147,285),(137,276),(130,264),(124,251),(119,237),(114,224),(110,208),(108,192),(104,176),(99,161),(95,149)]
STEM_LEFT = [(165,278),(192,286),(202,318),(209,353),(219,388),(236,417),(253,438),(269,461),(281,482),(290,512),(295,540),(299,572),(303,594),(313,606),(306,614),(288,614),(273,610),(266,602),(265,583),(262,559),(257,532),(249,508),(237,487),(223,466),(209,445),(196,421),(188,398),(182,373),(177,348),(173,324)]
CAP_RIGHT = [(216,322),(222,314),(232,313),(240,302),(253,301),(260,290),(270,287),(278,282),(289,278),(300,275),(310,274),(320,276),(330,278),(340,277),(350,281),(361,282),(372,287),(382,294),(391,301),(402,310),(411,320),(420,329),(422,336),(416,344),(405,350),(395,355),(386,363),(374,367),(361,371),(349,376),(339,380),(327,384),(315,387),(302,386),(291,387),(280,384),(267,383),(255,379),(244,373),(235,366),(227,357),(220,348),(216,339)]
STEM_RIGHT = [(299,373),(332,369),(340,379),(335,400),(329,425),(325,451),(323,479),(323,504),(325,532),(328,559),(330,581),(333,598),(326,610),(313,613),(300,608),(294,597),(294,578),(296,552),(296,527),(295,502),(294,477),(295,451),(296,427),(299,404)]


def header(w, h, label):
    return f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {w} {h}" role="img" aria-label="{label}">\n'


def extract(image, polygons, box, filename):
    mask = Image.new('L', image.size)
    draw = ImageDraw.Draw(mask)
    for polygon in polygons:
        draw.polygon(polygon, fill=255)
    mask = mask.crop(box)
    gray = ImageOps.grayscale(image.crop(box)).filter(ImageFilter.GaussianBlur(.45))
    w, h = mask.size
    runs = defaultdict(list)
    raster = Image.new('RGBA', (w, h))
    pixels = raster.load()
    for y in range(h):
        x = 0
        while x < w:
            if not mask.getpixel((x, y)):
                x += 1
                continue
            level = min(9, gray.getpixel((x, y)) * 10 // 190)
            start = x
            while x < w and mask.getpixel((x, y)) and min(9, gray.getpixel((x, y)) * 10 // 190) == level:
                pixels[x, y] = tuple(bytes.fromhex(PALETTE[level][1:])) + (255,)
                x += 1
            runs[level].append(f'M{start} {y}h{x-start}v1h-{x-start}z')
    svg = header(w, h, 'Lavender mushrooms extracted from a photograph')
    for level, parts in sorted(runs.items()):
        svg += f'  <path fill="{PALETTE[level]}" d="{" ".join(parts)}"/>\n'
    (OUT / filename).write_text(svg + '</svg>\n')
    return raster


def contours(w, h, test, minimum, stride):
    inside = bytearray(test(x, y) for y in range(h) for x in range(w))
    edges = defaultdict(list)
    def ok(x, y):
        return 0 <= x < w and 0 <= y < h and inside[y*w+x]
    for y in range(h):
        for x in range(w):
            if not ok(x, y):
                continue
            if not ok(x, y-1): edges[(x,y)].append((x+1,y))
            if not ok(x+1, y): edges[(x+1,y)].append((x+1,y+1))
            if not ok(x, y+1): edges[(x+1,y+1)].append((x,y+1))
            if not ok(x-1, y): edges[(x,y+1)].append((x,y))
    paths = []
    while edges:
        start = next(iter(edges)); point = start; loop = []
        while point in edges:
            loop.append(point)
            nxt = edges[point].pop()
            if not edges[point]: del edges[point]
            point = nxt
            if point == start: break
        if point != start or len(loop) < minimum: continue
        pts = loop[::stride]
        if len(pts) < 4: continue
        def mid(a, b): return ((a[0]+b[0])/2, (a[1]+b[1])/2)
        def fmt(p): return f'{p[0]:g} {p[1]:g}'
        path = 'M' + fmt(mid(pts[-1], pts[0]))
        path += ''.join(' Q' + fmt(p) + ' ' + fmt(mid(p, pts[(i+1) % len(pts)])) for i, p in enumerate(pts)) + ' Z'
        paths.append(path)
    return ' '.join(paths)


def main():
    image = Image.open(SOURCE).convert('RGB')
    extract(image, [CAP_RIGHT], (210,270,427,391), 'mushroom-cap-lavender.svg')
    raster = extract(image, [CAP_LEFT, STEM_LEFT, CAP_RIGHT, STEM_RIGHT], (90,120,427,618), 'mushrooms-lavender.svg')
    w, h = raster.size
    alpha = raster.getchannel('A').filter(ImageFilter.GaussianBlur(1.5)).load()
    gray = raster.convert('RGB').convert('L')
    light = gray.filter(ImageFilter.GaussianBlur(2)).load()
    svg = header(w, h, 'Lavender mushrooms with smooth shaded contours')
    for color, threshold in zip(TOON, [None,55,75,97,120]):
        d = contours(w, h, lambda x, y: alpha[x,y] >= 128 and (threshold is None or light[x,y] >= threshold), 20, 3)
        svg += f'  <path fill="{color}" fill-rule="evenodd" d="{d}"/>\n'
    (OUT / 'mushrooms-lavender-toon.svg').write_text(svg + '</svg>\n')
    detail_alpha = raster.getchannel('A').filter(ImageFilter.GaussianBlur(1)).load()
    fine = gray.filter(ImageFilter.GaussianBlur(.8)).load()
    broad = gray.filter(ImageFilter.GaussianBlur(4)).load()
    d = contours(w, h, lambda x, y: detail_alpha[x,y] > 240 and broad[x,y] - fine[x,y] > 6, 12, 2)
    svg += f'  <path fill="#30203f" fill-opacity="0.65" fill-rule="evenodd" d="{d}"/>\n'
    (OUT / 'mushrooms-lavender-detailed.svg').write_text(svg + '</svg>\n')
    # Use a square canvas and breathing room so the same artwork can be
    # rasterized at all of the TV launcher and store sizes.
    artwork = svg[svg.index('\n') + 1:]
    icon = ('<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 500 500" '
            'role="img" aria-label="Lavender mushrooms">\n'
            '  <path fill="#000" d="M0 0h500v500H0z"/>\n'
            '  <circle cx="250" cy="250" r="214" fill="none" stroke="#cbb0dc" stroke-width="5"/>\n'
            '  <svg x="128" y="70" width="244" height="360" viewBox="0 0 337 498">\n'
            + artwork + '  </svg>\n</svg>\n')
    (ROOT / 'apps/tv/assets/mark.svg').write_text(icon)


if __name__ == '__main__':
    main()
