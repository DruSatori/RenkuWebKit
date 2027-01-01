#!/usr/bin/env python3
# Copyright (c) 2026 Dru Satori @ Druware Software Designs
# SPDX-License-Identifier: MIT
"""check-css.py LOG SCREENSHOT [--same OTHER_LOG OTHER_SCREENSHOT] [--tolerance N]

Compares a screenshot of css-opacity.html with the values the page logged. --same also compares the form controls, which
have no expected colours, with another screenshot. Needs Pillow. Exit code 0 when everything matches.
"""
import argparse
import re
import sys

from PIL import Image

MARKER = [(255, 0, 255), (0, 255, 255), (255, 0, 255)]


def near(a, b, tolerance):
    return all(abs(x - y) <= tolerance for x, y in zip(a, b))


class Shot:
    def __init__(self, log, image):
        text = open(log, encoding='utf-8').read()
        self.lines = re.findall(r'\b(?:CELL|TEXT|SAME) .*', text)
        ready = re.search(r'SUMMARY READY lines=(\d+)', text)
        if not ready or int(ready.group(1)) != len(self.lines):
            sys.exit(f'{log} is not complete: {len(self.lines)} lines')
        self.image = Image.open(image).convert('RGB')
        self.pixels = self.image.load()
        self.origin = self.find()

    def find(self):
        width, height = self.image.size
        for y in range(height - 8):
            for x in range(width - 24):
                if not near(self.pixels[x, y], MARKER[0], 40):
                    continue
                points = [(dx, dy) for dx in (1, 4, 6, 9, 12, 14, 17, 20, 22) for dy in (1, 4, 6)]
                if all(near(self.pixels[x + dx, y + dy], MARKER[dx // 8], 40) for dx, dy in points):
                    return x, y
        sys.exit('the page is not in the screenshot (no marker)')

    def at(self, x, y):
        x, y = x + self.origin[0], y + self.origin[1]
        return self.pixels[x, y] if x < self.image.width and y < self.image.height else None


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('log')
    parser.add_argument('screenshot')
    parser.add_argument('--same', nargs=2)
    parser.add_argument('--tolerance', type=int, default=4)
    args = parser.parse_args()
    shot = Shot(args.log, args.screenshot)
    other = Shot(*args.same) if args.same else None
    checks = failures = 0

    def report(ok, message):
        nonlocal checks, failures
        checks += 1
        failures += not ok
        print(f"{'PASS' if ok else 'FAIL'}: {message}")

    for line in shot.lines:
        kind, *rest = line.split(' ')
        if kind == 'CELL':
            x, y, colour, name = int(rest[0]), int(rest[1]), tuple(map(int, rest[2].split(','))), ' '.join(rest[3:])
            actual = shot.at(x, y)
            report(actual is not None and near(actual, colour, args.tolerance), f'{name} at {x},{y}: {actual}, expected {colour}')
        elif kind == 'TEXT':
            x, y, rx, ry = map(int, rest[:4])
            colour, name = tuple(map(int, rest[4].split(','))), ' '.join(rest[5:])
            # Inside a stem of the opaque text: the colour itself, with the same on both sides.

            def is_stem(dx, dy):
                return all(near(shot.at(rx + dx + d, ry + dy), (200, 60, 20), args.tolerance) for d in range(-2, 3))
            stems = [(dx, dy) for dy in range(12, 30) for dx in range(3, 57) if is_stem(dx, dy)]
            if not stems:
                report(False, f'{name}: no opaque text to compare with')
                continue
            wrong = [shot.at(x + dx, y + dy) for dx, dy in stems if not near(shot.at(x + dx, y + dy), colour, args.tolerance)]
            report(not wrong, f'{name}: {len(wrong)} of {len(stems)} pixels wrong, e.g. {wrong[:1]}, expected {colour}')
        elif other:
            x, y, width, height = map(int, rest[:4])
            differing = sum(shot.at(x + dx, y + dy) != other.at(x + dx, y + dy) for dx in range(width) for dy in range(height))
            report(not differing, f"same as the other build: {' '.join(rest[4:])}: {differing} pixels differ")
    print(f"SUMMARY {'FAIL' if failures else 'PASS'} checks={checks} failures={failures}")
    return bool(failures)


if __name__ == '__main__':
    sys.exit(main())
