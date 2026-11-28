#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 voodoomods
"""Run stock Goose samples on the PC and on a board, and diff the output.

    python tests/conformance.py                 # default sample set
    python tests/conformance.py 08_bignum 19_vm # just these
    python tests/conformance.py --reserve 64K   # bigger data stacks
    python tests/conformance.py --target h7     # STM32H743 instead of the ESP32-S3

The PC side is `goose run` (the reference implementation). The board side is
the same source through mg.py's pipeline. Results go to build/conformance/.
"""
import argparse
import re
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from microgoose import core as mg  # noqa: E402

SAMPLES = mg.GOOSE.parent / "samples"
DEFAULT = ["01_tour", "03_strings", "04_errors", "05_shapes", "06_functions", "08_bignum",
           "11_maze", "12_huffman", "14_bst", "16_records", "19_vm", "20_life"]
OUT = ROOT / "build/conformance"  # per target: build/conformance/<target>/


def board_output(raw: str) -> tuple[str, str]:
    """The program's stdout from a console capture, and how it ended."""
    raw = raw.replace("\r\n", "\n")
    m = re.search(r"\[microgoose\] starting Goose program[^\n]*\n", raw)
    body = raw[m.end():] if m else raw
    body = re.sub(r"^I \(\d+\) main_task: Returned from app_main\(\)\n", "", body, flags=re.M)
    e = re.search(r"\n?\[microgoose\] program exited with code (-?\d+)", body)
    if e:
        # mg_report_exit prints "\n[microgoose] ..."; the regex eats exactly that
        # "\n", so what precedes it is the program's output byte for byte.
        return body[:e.start()], f"exit {e.group(1)}"
    for mark in ("goose runtime error", "Guru Meditation", "abort() was called",
                 "[microgoose] program ended"):
        i = body.find(mark)
        if i >= 0:
            return body[:i], body[i:].split("\n")[0].strip()
    return body, "no end marker (timeout)"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("names", nargs="*")
    ap.add_argument("--reserve", default="16K")
    ap.add_argument("--seconds", type=float, default=60)
    ap.add_argument("--target", choices=mg.TARGETS, default="s3")
    a = ap.parse_args()
    global OUT
    OUT = OUT / a.target
    OUT.mkdir(parents=True, exist_ok=True)
    names = a.names or DEFAULT
    mg.ensure_goose()
    rows = []
    for name in names:
        src = SAMPLES / f"{name}.goose"
        ref = subprocess.run([str(mg.GOOSE), str(src)], capture_output=True, text=True,
                             encoding="utf-8", errors="replace").stdout.replace("\r\n", "\n")
        (OUT / f"{name}.host.txt").write_text(ref, encoding="utf-8")
        t0 = time.time()
        mg.emit(src, mg.parse_size(a.reserve), False, a.target)
        r = mg.pio(a.target, capture=True)
        if r.returncode:
            (OUT / f"{name}.build.txt").write_text(r.stdout + r.stderr, encoding="utf-8")
            rows.append((name, "BUILD FAIL", "", 0))
            print(f"{name}: build failed (see {OUT / (name + '.build.txt')})", flush=True)
            continue
        size = re.search(r"Flash: \[.*?\]\s+[\d.]+% \(used (\d+) bytes", r.stdout)
        rtt = mg.TARGETS[a.target]["console"] == "rtt"
        if not rtt:
            r = mg.pio(a.target, "-t", "upload", "--upload-port", mg.find_port(), capture=True)
            if r.returncode:
                rows.append((name, "FLASH FAIL", "", 0))
                print(r.stdout[-1500:], r.stderr[-1500:])
                continue
        raw = mg.monitor(a.seconds, a.target, until_end=True, echo=False, program=rtt)
        (OUT / f"{name}.board.raw.txt").write_text(raw, encoding="utf-8")
        got, how = board_output(raw)
        (OUT / f"{name}.board.txt").write_text(got, encoding="utf-8")
        ok = got == ref and how == "exit 0"
        ndiff = sum(1 for x, y in zip(got.splitlines(), ref.splitlines(), strict=False) if x != y) + \
            abs(len(got.splitlines()) - len(ref.splitlines()))
        verdict = "PASS" if ok else ("DIFF" if how == "exit 0" else "FAIL")
        rows.append((name, verdict, how, ndiff))
        print(f"{name:16} {verdict:5} {how:40} differing lines: {ndiff:3}  "
              f"app {int(size.group(1)) // 1024 if size else '?'} KB  ({time.time() - t0:.0f}s)", flush=True)
    print("\nsummary:", ", ".join(f"{n}={v}" for n, v, _, _ in rows))


if __name__ == "__main__":
    main()
