#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
"""Run stock Goose samples on the PC and on a board, and diff the output.

    python tests/conformance.py                 # every sample a board can run
    python tests/conformance.py 08_bignum 19_vm # just these
    python tests/conformance.py --reserve 64K   # bigger data stacks
    python tests/conformance.py --target h7     # STM32H743 instead of the ESP32-S3

The PC side is `goose run` (the reference implementation), in the samples
folder with the sample's stdin. For the samples `goose run` cannot run
(threads, C functions), it is the output of a native 64-bit build, kept in
tests/expected/. The board side is the same source through MicroGoose's
pipeline, with the sample's data files in the board's file tree. Only stdout
is compared: the samples print their timings on stderr, which MicroGoose
shows in red and this strips. Results go to build/conformance/.
"""
import argparse
import os
import re
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from microgoose import core as mg  # noqa: E402

SAMPLES = mg.GOOSE.parent / "samples"
EXPECTED = ROOT / "tests/expected"

# What a sample needs besides its source: data files and stdin (paths in the
# samples folder), C headers for its extern fns, and bigger data stacks.
NEEDS = {
    "02_memory": {"reserve": "4M"},
    "21_raytrace": {"reserve": "512K"},
    "22_image_filters": {"reserve": "512K"},
    "15_word_freq": {"data": ["data/alice.txt"]},
    "17_calc": {"stdin": "data/calc.stdin"},
    "18_json": {"data": ["data/sample.json"]},
    "24_call_c": {"include": ["call_c.h"]},
    "25_serialize": {"data": ["data/alice.txt"]},
}

# The samples no microcontroller here can run, and why.
UNSUPPORTED = {
    "07_sieve": "one 10 MB array; the largest board has 8 MB of PSRAM",
    "09_sorting": "sorts a million numbers through 4 MB arrays: over 8 MB in all",
    "27_gfx_cube": "draws in a desktop window (the gfx package: OpenGL)",
    "28_physics_boxes": "draws in a desktop window (gfx, physics)",
    "29_ui_todo": "draws in a desktop window (gfx, ui)",
    "30_mini_minecraft": "draws in a desktop window (gfx)",
    "31_mini_doom": "draws in a desktop window (gfx, audio) from a 4.8 MB WAD",
}

# The samples a particular board can't run, and why. Goose gives every data
# stack the same reservation, so a program with one big stack among ten
# needs ten big ones; a PC's virtual memory only commits what is touched,
# and these boards have no MMU over their RAM to do the same.
TARGET_LIMITS = {
    "esp32": {   # the WROOM-32: no PSRAM (the WROVER-E has 4 MB, and could)
        "02_memory": "a 1.2 MB array in one of 10 data stacks; 300 KB of RAM",
        "21_raytrace": "a 192 KB image in one of 7 data stacks; 300 KB of RAM",
        "22_image_filters": "four 192 KB images across 8 data stacks; 300 KB of RAM",
        "25_serialize": "26 data stacks, one over 8 KB; 26 x 12 KB doesn't fit in 300 KB",
    },
    "s3": {
        "02_memory": "a 1.2 MB array in one of 10 data stacks; 8 MB of PSRAM",
    },
    "h7": {
        "02_memory": "a 1.2 MB array in one of 10 data stacks; 500 KB of RAM",
        "21_raytrace": "a 192 KB image in one of 7 data stacks; 500 KB of RAM",
        "22_image_filters": "four 192 KB images across 8 data stacks; 500 KB of RAM",
    },
    "pico2w": {
        "02_memory": "a 1.2 MB array in one of 10 data stacks; 520 KB of RAM",
        "21_raytrace": "a 192 KB image in one of 7 data stacks; 520 KB of RAM",
        "22_image_filters": "four 192 KB images across 8 data stacks; 520 KB of RAM",
    },
}

# Smaller data stacks where a sample needs many of them on a small board.
TARGET_RESERVE = {
    # The WROOM's ~300 KB: 03_strings has 16 data stacks, and the thread
    # samples' workers each bring stacks of their own.
    "esp32": {"03_strings": 8 * 1024, "23_mandelbrot_threads": 8 * 1024,
              "32_pool_worker_snapshots": 8 * 1024},
}

ALL = sorted(p.stem for p in SAMPLES.glob("[0-9][0-9]_*.goose"))
DEFAULT = [n for n in ALL if n not in UNSUPPORTED]
OUT = ROOT / "build/conformance"  # per target: build/conformance/<target>/
STDERR = re.compile(r"\x1b\[31m(.*?)\x1b\[0m", re.S)   # how the boards show stderr


def reference(name: str) -> str:
    """What the sample prints on a PC."""
    expected = EXPECTED / f"{name}.txt"
    if expected.exists():
        return expected.read_text(encoding="utf-8")
    need = NEEDS.get(name, {})
    stdin = (SAMPLES / need["stdin"]).read_bytes() if "stdin" in need else b""
    r = subprocess.run([str(mg.GOOSE), f"{name}.goose"], cwd=SAMPLES, input=stdin,
                       capture_output=True)
    for f in ("raytrace.ppm", "blurred.pgm", "edges.pgm", "index.gsx"):   # what samples write
        (SAMPLES / f).unlink(missing_ok=True)
    return r.stdout.decode("utf-8", "replace").replace("\r\n", "\n")


def split_stderr(text: str) -> tuple[str, str]:
    """A board's console text as (stdout, stderr)."""
    err = "".join(STDERR.findall(text))
    return STDERR.sub("", text).replace("\x1b[31m", "").replace("\x1b[0m", ""), err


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
        return split_stderr(body[:e.start()])[0], f"exit {e.group(1)}"
    for mark in ("goose runtime error", "Guru Meditation", "abort() was called",
                 "[microgoose] program ended"):
        i = body.find(mark)
        if i >= 0:
            return split_stderr(body[:i])[0], body[i:].split("\n")[0].strip()
    return split_stderr(body)[0], "no end marker (timeout)"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("names", nargs="*")
    ap.add_argument("--reserve", default="16K")
    ap.add_argument("--seconds", type=float, default=60)
    ap.add_argument("--target", choices=mg.TARGETS, default="s3")
    ap.add_argument("--emulate", action="store_true",
                    help="run each sample in the target's emulator instead of on the board")
    ap.add_argument("--port", metavar="PORT",
                    help="the ESP32 board's serial port (default: MG_PORT, or the one found)")
    a = ap.parse_args()
    if a.port:
        os.environ["MG_PORT"] = a.port
    global OUT
    OUT = OUT / (a.target + (f"-{mg.TARGETS[a.target]['emulator']['tool']}" if a.emulate else ""))
    OUT.mkdir(parents=True, exist_ok=True)
    names = a.names or DEFAULT
    mg.ensure_goose()
    rows = []
    for name in names:
        why = UNSUPPORTED.get(name) or TARGET_LIMITS.get(a.target, {}).get(name)
        if why:
            print(f"{name:16} SKIP  {why}", flush=True)
            continue
        src = SAMPLES / f"{name}.goose"
        ref = reference(name)
        (OUT / f"{name}.host.txt").write_text(ref, encoding="utf-8")
        t0 = time.time()
        need = NEEDS.get(name, {})
        reserve = TARGET_RESERVE.get(a.target, {}).get(name) or max(
            mg.parse_size(a.reserve), mg.parse_size(need.get("reserve", "0")))
        mg.emit(src, reserve, False, a.target,
                data=[SAMPLES / d for d in need.get("data", [])],
                stdin=SAMPLES / need["stdin"] if "stdin" in need else None,
                includes=need.get("include", []))
        r = mg.pio(a.target, capture=True)
        if r.returncode:
            (OUT / f"{name}.build.txt").write_text(r.stdout + r.stderr, encoding="utf-8")
            rows.append((name, "BUILD FAIL", "", 0))
            print(f"{name}: build failed (see {OUT / (name + '.build.txt')})", flush=True)
            continue
        size = re.search(r"Flash: \[.*?\]\s+[\d.]+% \(used (\d+) bytes", r.stdout)
        rtt = mg.TARGETS[a.target]["console"] == "rtt"
        usb = mg.TARGETS[a.target]["console"] == "usb"
        if usb and not a.emulate:
            # it starts once flashed, and waits for the monitor
            port = mg.pico_port()
            r = mg.pio(a.target, "-t", "nobuild", "-t", "upload",
                       *(["--upload-port", port] if port else []), capture=True)
            if r.returncode:
                rows.append((name, "FLASH FAIL", "", 0))
                print(r.stdout[-1500:], r.stderr[-1500:])
                continue
        elif not rtt and not a.emulate:
            # left in the bootloader: the monitor's reset starts it, once
            r = mg.pio(a.target, "-t", "upload", "--upload-port", mg.find_port(), capture=True,
                       env={"MG_UPLOAD_AFTER": "no-reset"})
            if r.returncode:
                rows.append((name, "FLASH FAIL", "", 0))
                print(r.stdout[-1500:], r.stderr[-1500:])
                continue
        raw = mg.monitor(a.seconds, a.target, until_end=True, echo=False, program=rtt,
                         emulator=a.emulate, reset=not usb)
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
    sys.exit(0 if rows and all(v == "PASS" for _, v, _, _ in rows) else 1)


if __name__ == "__main__":
    main()
