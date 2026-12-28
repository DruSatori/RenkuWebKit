#!/usr/bin/env python3
# Copyright (c) 2026 Dru Satori @ Druware Software Designs
# SPDX-License-Identifier: MIT
"""bench-report.py RESULT...: one table from the logs of one or more runs of the page's benchmark mode (?auto=bench).

RESULT is a directory with page.log (what the page logged, each line after its time), cpu.log (video-bench --cpu) and
browser.out (standard error of the browser, with WEBKIT_MEDIA_DEBUG=1). Each value is the mean of the runs, with the lowest
and the highest. CPU use is, per run, the median of the seconds in which a clip played, without the first and the last, in %
of one CPU. The rows "repaint" are a box painted again at the same size and rate without video: the page's own part.
"""
import re
import statistics
import sys

rows = {}  # name: {column: [value of each run]}


def add(name, column, value):
    rows.setdefault(name, {}).setdefault(column, []).append(float(value))


for directory in sys.argv[1:]:
    samples = []
    for line in open(f"{directory}/cpu.log"):
        fields = line.split()
        if fields and fields[0].isdigit():
            samples.append((int(fields[0]), {n: int(v.rstrip("%")) for n, v in (f.rsplit("=", 1) for f in fields[1:])}))
    costs = [line for line in open(f"{directory}/browser.out", errors="replace") if line.startswith("[mse] ")]
    started = {}
    for line in open(f"{directory}/page.log"):
        time, _, message = line.rstrip("\n").partition(" ")
        if match := re.search(r"BENCH (.+) start$", message):
            started[match[1]] = float(time)
        elif match := re.search(r"BENCH (repaint \w+) end$|(?:PASS|FAIL): BENCH ([^:]+): (\d+) frames, (\d+) dropped.* (\d+) waiting, longest timer delay (\d+)", message):
            name = match[1] or match[2]
            during = [use for at, use in samples if started[name] + 2 <= at <= float(time) - 1]
            for process in during[0] if during else []:
                add(name, process[:12] + " %", statistics.median(use[process] for use in during))
            if match[2]:
                add(name, "frames", match[3])
                add(name, "dropped", match[4])
                add(name, "delay ms", match[6])
                cost = costs.pop(0) if costs else ""
                if paints := re.search(r"\((\d+) paints", cost):
                    add(name, "painted", paints[1])
                for what, value in re.findall(r"(decode|convert|draw) ([\d.]+) ms", cost):
                    add(name, what + " ms", value)

columns = list(dict.fromkeys(column for row in rows.values() for column in row))
print("| |" + "|".join(columns) + "|\n|" + "---|" * (len(columns) + 1))
for name, row in rows.items():
    cells = []
    for column in columns:
        values = row.get(column)
        cells.append(f"{statistics.mean(values):.4g} ({min(values):g}-{max(values):g})" if values else "")
    print(f"|{name}|" + "|".join(cells) + "|")
