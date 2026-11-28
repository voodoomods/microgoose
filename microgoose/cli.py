# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
"""The `microgoose` command (also `python -m microgoose`, and `python mg.py` in a checkout)."""
import argparse
import os
import shutil
import sys
from pathlib import Path

from . import __version__, core
from .goose import GOOSE_VERSION, ensure_goose

EPILOG = """\
examples:
  microgoose new blinky --example blink      start a project from an example
  microgoose run blinky/main.goose           build, flash, show the output (ESP32-S3)
  microgoose run main.goose --target h7      STM32H743 over ST-Link
  microgoose build main.goose --reserve 64K  bigger data stacks
  microgoose run main.goose --data data      files the program can read_file

targets:
""" + "\n".join(f"  {k:6} {v['about']}" for k, v in core.TARGETS.items()) + """

environment:
  MG_TARGET         default --target
  MG_PORT           serial port for the ESP32 targets (e.g. COM5, /dev/ttyUSB0)
  GOOSE             use this Goose compiler instead of the pinned download
  MICROGOOSE_HOME   where the compiler and build workspace live (~/.microgoose)

docs: https://microgoose.dev
"""

STARTER = """\
// A MicroGoose program: plain Goose, plus hardware through `import esp;`.
// Run it:  microgoose run {path} --target s3   (or esp32, h7)
import esp;

fn main() {{
    print("hello from Goose at ", cpu_mhz(), " MHz");
    for i: i32 in 5 {{
        print("tick ", i, " at ", millis(), " ms");
        delay_ms(500);
    }}
}}
"""


def cmd_new(a) -> None:
    dest = Path(a.name)
    main = dest / "main.goose"
    if main.exists():
        sys.exit(f"{main} already exists")
    dest.mkdir(parents=True, exist_ok=True)
    if a.example:
        src = core.TEMPLATES / "examples" / f"{a.example}.goose"
        if not src.exists():
            names = sorted(p.stem for p in (core.TEMPLATES / "examples").glob("*.goose"))
            sys.exit(f"no example {a.example!r}; choose from: {', '.join(names)}")
        shutil.copyfile(src, main)
    else:
        main.write_text(STARTER.format(path=main.as_posix()), encoding="utf-8")
    print(f"created {main}\nnext:    microgoose run {main.as_posix()} --target s3")


def build_parser() -> argparse.ArgumentParser:
    ap = argparse.ArgumentParser(
        prog="microgoose", description="Run Goose language programs on microcontrollers.",
        epilog=EPILOG, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--version", action="version",
                    version=f"microgoose {__version__} (Goose {GOOSE_VERSION})")
    sub = ap.add_subparsers(dest="cmd", required=True, metavar="command")
    helps = {"build": "compile a program to firmware", "run": "build, flash and show the output",
             "flash": "flash the last build", "monitor": "reset the board and show its console"}
    for name, h in helps.items():
        p = sub.add_parser(name, help=h)
        p.add_argument("--target", choices=core.TARGETS, default=os.environ.get("MG_TARGET", "s3"))
        if name in ("build", "run"):
            p.add_argument("src", type=Path, help="the .goose file with main()")
            p.add_argument("--reserve", default="16K", help="bytes per data stack (default 16K)")
            p.add_argument("--debug", action="store_true", help="Goose range and overflow checks on")
            p.add_argument("--data", action="append", default=[], metavar="PATH",
                           help="a file or folder for the board's file tree (repeatable); "
                                "read_file sees it at its path relative to the program")
            p.add_argument("--stdin", type=Path, metavar="FILE",
                           help="what read_line and read_stdin read on the board")
            p.add_argument("--include", action="append", default=[], metavar="HEADER",
                           help="a C header beside the program, for its extern fns (repeatable)")
        if name in ("run", "monitor"):
            p.add_argument("--seconds", type=float, default=30, help="how long to show output")
            p.add_argument("--renode", action="store_true",
                           help="run the firmware in the Renode emulator instead of on a board")
    p = sub.add_parser("new", help="start a project folder with a main.goose")
    p.add_argument("name")
    p.add_argument("--example", help="copy one of the bundled examples (hello, blink, sieve, threads, ...)")
    sub.add_parser("setup", help="download and verify the Goose compiler now")
    return ap


def main(argv=None) -> None:
    a = build_parser().parse_args(argv)
    if a.cmd == "new":
        return cmd_new(a)
    if a.cmd == "setup":
        print(ensure_goose())
        return
    rtt = core.TARGETS[a.target]["console"] == "rtt"
    if a.cmd in ("build", "run"):
        core.emit(a.src.resolve(), core.parse_size(a.reserve), a.debug, a.target,
                  data=a.data, stdin=a.stdin, includes=a.include)
        core.pio(a.target)
    if a.cmd == "flash":
        if rtt:
            core.monitor(5, a.target, program=True)
        else:
            core.flash(a.target)
    if a.cmd == "run":
        if a.renode:
            core.monitor(a.seconds, a.target, until_end=True, renode=True)
            return
        if not rtt:
            core.flash(a.target)
        core.monitor(a.seconds, a.target, until_end=True, program=rtt)
    if a.cmd == "monitor":
        core.monitor(a.seconds, a.target, until_end=a.renode, renode=a.renode)
