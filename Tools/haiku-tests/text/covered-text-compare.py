#!/usr/bin/env python3
# Copyright (c) 2026 Dru Satori @ Druware Software Designs
# SPDX-License-Identifier: MIT
# covered-text-compare.py LOG NEW NEW-NOCLIP BEFORE: screenshots (PPM) of covered-text.html in the new browser, there with ?noclip, and in the one from before; LOG has the page's RECT lines.
import re
import sys

def read(path):
    data = open(path, 'rb').read()
    head = re.match(rb'P6\s+(\d+)\s+(\d+)\s+255\s', data)
    width, height, pixels = int(head[1]), int(head[2]), data[head.end():]
    at = pixels.find(b'\xff\x00\xff' * 4)  # the mark at the page's first pixel
    if at < 0 or at % 3:
        sys.exit(f'{path}: no mark, is something in front of the page?')
    return width, pixels, at // 3 % width, at // 3 // width

def row(image, x, y, count):
    width, pixels, left, top = image
    first = 3 * ((top + y) * width + left + x)
    return pixels[first:first + 3 * count]

log, *paths = sys.argv[1:]
new, noclip, before = (read(path) for path in paths)
WIDTH, HEIGHT = 1200, 780
places = {m[1]: (m[2], *map(int, m.groups()[2:])) for m in re.finditer(r'RECT (\S+) (covered|asbefore) (-?\d+) (-?\d+) (\d+) (\d+)', open(log, errors='replace').read())}
if len(places) < 20:
    sys.exit(f'only {len(places)} places in {log}')
changed = bytearray(WIDTH * HEIGHT)  # the pixels that are not as before
for y in range(HEIGHT):
    a, b = row(new, 0, y, WIDTH), row(before, 0, y, WIDTH)
    if a != b:
        for x in range(WIDTH):
            changed[y * WIDTH + x] = a[3 * x:3 * x + 3] != b[3 * x:3 * x + 3]
failures = 0
for name, (kind, x, y, width, height) in places.items():
    x, y, right, bottom = max(x, 0), max(y, 0), min(x + width, WIDTH), min(y + height, HEIGHT)
    count = sum(sum(changed[line * WIDTH + x:line * WIDTH + right]) for line in range(y, bottom))
    if kind == 'covered':
        off = sum(1 for line in range(y, bottom) for p, q in [(row(new, x, line, right - x), row(noclip, x, line, right - x))] if p != q for i in range(0, len(p), 3) if p[i:i + 3] != q[i:i + 3])
        good, text = not off, f'{off} pixels not as without the clip, {count} changed' + ('' if count else ' (NOTHING CHANGED: is the mask still there?)')
        for line in range(y, bottom):
            changed[line * WIDTH + x:line * WIDTH + right] = bytes(right - x)
    else:
        good, text = not count, f'{count} pixels not as before'
    failures += not good
    print(f'{"PASS" if good else "FAIL"}: {name}: {text}')
rest = sum(changed)
failures += rest > 0
print(f'{"FAIL" if rest else "PASS"}: outside of the covered texts: {rest} pixels not as before')
print(f'SUMMARY {"FAIL" if failures else "PASS"} checks={len(places) + 1} failures={failures}')
