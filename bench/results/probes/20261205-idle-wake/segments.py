# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
"""The wake probe's segments, Goose against C: reads the `wp` lines of each
boot (wake_probe.h) from the run folders given, and prints each segment's
median per boot and the median of those, in cycles at 240 MHz (4.17 ns
each), one table for each board and case.

    python segments.py RUN_DIR [RUN_DIR ...]

A run's first dump with edges in it is `pin_idle`, the second `pin_busy`.
Each column is a run's implementation and label, from its folder's name
(`...-s3-goose-773c8c6-pins-s1` is `goose:s1` on the S3), in the order
the folders are given."""
import re
import statistics
import sys
from collections import defaultdict
from pathlib import Path

HEAD = re.compile(r"^wp (\w+) run (\d+) isr (\d+) task (\d+) used (\d+) other_core (\d+) "
                  r"not_waited (\d+) mhz (\d+)")
SEG = re.compile(r"^wp (\w+) run (\d+) (\w+) n (\d+)(?: min (\d+) med (\d+) p90 (\d+) p99 (\d+) max (\d+))?")
CASES = ("pin_idle", "pin_busy")


NAME = re.compile(r"-(s3|esp32)-(c|goose)-[0-9a-f]{7}-pins-(.+)$")
BOARDS = {"s3": "ESP32-S3", "esp32": "ESP32 WROOM-32"}


def boots(run: Path):
    for f in sorted(run.glob("boot*.txt"), key=lambda p: int(p.stem[4:])):
        dumps, cur = [], None
        for line in f.read_text(encoding="utf-8", errors="replace").splitlines():
            line = line.strip()
            m = HEAD.match(line)
            if m:
                impl, isr, used, other, nw, mhz = (m.group(1), int(m.group(3)), int(m.group(5)),
                                                   int(m.group(6)), int(m.group(7)), int(m.group(8)))
                cur = {"impl": impl, "isr": isr, "used": used, "other_core": other,
                       "not_waited": nw, "mhz": mhz, "seg": {}} if isr else None
                if cur:
                    dumps.append(cur)
                continue
            m = SEG.match(line)
            if m and cur and m.group(5):
                cur["seg"][m.group(3)] = [int(x) for x in m.group(5, 6, 7, 8, 9)]
        yield f.name, dumps


def main(dirs):
    # (board, column, case) -> segment -> [boot medians in cycles]
    med = defaultdict(lambda: defaultdict(list))
    odd = []
    cols = []
    for d in map(Path, dirs):
        m = NAME.search(d.name)
        if not m:
            sys.exit(f"{d.name}: not a run folder of this probe")
        board, col = m.group(1), f"{m.group(2)}:{m.group(3)}"
        if col not in cols:
            cols.append(col)
        for name, dumps in boots(d):
            if len(dumps) != len(CASES):
                odd.append(f"{d.name}/{name}: {len(dumps)} dumps")
            for case, dump in zip(CASES, dumps):
                if dump["mhz"] != 240:
                    odd.append(f"{d.name}/{name}: {dump['mhz']} MHz")
                if case == "pin_idle" and dump["used"] != 1000:
                    odd.append(f"{d.name}/{name} {case}: used {dump['used']} of 1000")
                for seg, v in dump["seg"].items():
                    med[(board, col, case)][seg].append(v[1])
    for line in odd:
        print("note:", line)
    for board in BOARDS:
        for case in CASES:
            have = [c for c in cols if (board, c, case) in med]
            if not have:
                continue
            segs = sorted({s for c in have for s in med[(board, c, case)]})
            print(f"\n{BOARDS[board]}, {case}: median of the boots' medians, cycles at 240 MHz;"
                  " the boots' own in brackets where they differ")
            print("| segment | " + " | ".join(have) + " |")
            print("|---|" + "---|" * len(have))
            for s in segs:
                cells = []
                for c in have:
                    v = med[(board, c, case)].get(s, [])
                    if not v:
                        cells.append("—")
                        continue
                    cells.append(f"{statistics.median(v):,.0f}"
                                 + (f" [{', '.join(str(x) for x in v)}]" if len(set(v)) > 1 else ""))
                print(f"| `{s}` | " + " | ".join(cells) + " |")


if __name__ == "__main__":
    main(sys.argv[1:])
