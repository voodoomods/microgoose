# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
"""The `microgoose` command (also `python -m microgoose`, which needs no install in a checkout)."""
import argparse
import getpass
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
  microgoose new lights --example velxio/traffic
  microgoose velxio lights/main.goose        files for the velxio.dev browser simulator
  microgoose vscode main.goose --target h7   VS Code tasks and settings for its folder
  microgoose build main.goose --reserve 64K  bigger data stacks
  microgoose build main.goose --worker-reserve 4K  smaller ones for its workers
  microgoose build main.goose --worker-stack 4K    a smaller native stack for each worker
  microgoose run main.goose --data data      files the program can read_file
  microgoose wifi MyNetwork                  save the WiFi network for `import net;`
  microgoose run main.goose --ota            send it over WiFi to a networked board
  microgoose ssh                             a shell on a networked board (ls, cat, log, ...)
  microgoose sftp                            its files, over SFTP

targets:
""" + "\n".join(f"  {k:6} {v['about']}" for k, v in core.TARGETS.items()) + """

environment:
  MG_TARGET         default --target
  MG_PORT           default --port
  MG_WIFI_SSID      WiFi network for `import net;` (instead of `microgoose wifi`)
  MG_WIFI_PASSWORD  its password
  GOOSE             use this Goose compiler instead of the pinned download
  MICROGOOSE_HOME   where the compiler and build workspace live (~/.microgoose)

docs: https://microgoose.dev
"""

STARTER = """\
// A MicroGoose program: plain Goose, plus hardware through `import mcu;`.
// Run it:  microgoose run {path} --target s3   (or esp32, h7, pico2w)
import mcu;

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
    if a.example:
        examples = core.TEMPLATES / "examples"
        src = examples / f"{a.example}.goose"
        folder = examples / a.example           # an example with its circuit: velxio/traffic
        if not src.exists() and not (folder / "main.goose").exists():
            names = sorted([p.stem for p in examples.glob("*.goose")]
                           + [p.parent.relative_to(examples).as_posix()
                              for p in examples.glob("*/*/main.goose")])
            sys.exit(f"no example {a.example!r}; choose from: {', '.join(names)}")
        dest.mkdir(parents=True, exist_ok=True)
        if src.exists():
            shutil.copyfile(src, main)
        else:
            shutil.copytree(folder, dest, dirs_exist_ok=True)
    else:
        dest.mkdir(parents=True, exist_ok=True)
        main.write_text(STARTER.format(path=main.as_posix()), encoding="utf-8")
    print(f"created {main.as_posix()}")
    circuit = (dest / "diagram.json").exists()
    target = a.target or ("esp32" if circuit else "s3")    # Velxio's board is a WROOM-32
    for line in core.write_vscode(main, target):
        print(f"editor:  {line}")
    mg = core.command()
    if circuit:
        print(f"next:    {mg} run {main.as_posix()} --target {target}   (with no board, in "
              f"the Velxio simulator: {mg} velxio {main.as_posix()})")
    else:
        others = ", ".join(t for t in core.TARGETS if t != target)
        print(f"next:    {mg} run {main.as_posix()} --target {target}   (or {others})")
    print(f"         or open the folder {dest.as_posix()} in VS Code: Ctrl+Shift+B runs it")
    print(f"         ({core.vscode_install_line()})")


def cmd_vscode(a) -> None:
    if not a.src.is_file():
        sys.exit(f"no {a.src.as_posix()}: name the program's .goose file (default main.goose)")
    for line in core.write_vscode(a.src, a.target, a.force):
        print(line)
    print(core.vscode_install_line())


def cmd_velxio(a) -> None:
    core.emit(a.src.resolve(), core.parse_size(a.reserve), a.debug, core.VELXIO_TARGET)
    core.pio(core.VELXIO_TARGET)
    files = core.velxio_files(a.src.resolve(), a.out)
    for f in files:
        print(f"wrote {f}")
    steps = ["open https://velxio.dev/editor"]
    if len(files) > 1:
        steps.append(f"File > Import project: {files[1].name} (the board and its circuit)")
    else:
        steps.append("add an ESP32 DevKit V1 board (no diagram.json beside the program)")
    steps += [f"File > Upload firmware: {files[0].name}", "press Run; Serial shows print()"]
    print("in Velxio:\n" + "\n".join(f"  {i}. {s}" for i, s in enumerate(steps, 1)))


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
            p.add_argument("--worker-reserve", default=None, metavar="SIZE",
                           help="bytes per data stack of a thread_spawn worker "
                                "(default: as --reserve)")
            p.add_argument("--worker-stack", default=None, metavar="SIZE",
                           help="bytes of native stack for a thread_spawn worker (default 16K)")
            p.add_argument("--stack-report", action="store_true",
                           help="measure each stack's use and print it when the program ends "
                                "(and at stack_report())")
            p.add_argument("--debug", action="store_true", help="Goose range and overflow checks on")
            p.add_argument("--data", action="append", default=[], metavar="PATH",
                           help="a file or folder for the board's file tree (repeatable); "
                                "read_file sees it at its path relative to the program")
            p.add_argument("--stdin", type=Path, metavar="FILE",
                           help="what read_line and read_stdin read on the board")
            p.add_argument("--include", action="append", default=[], metavar="HEADER",
                           help="a C header beside the program, for its extern fns (repeatable)")
            p.add_argument("--net", action="store_true",
                           help="networking without `import net;`: join the saved WiFi network "
                                "before main(), and take updates over it (ESP32 targets)")
            p.add_argument("--name", metavar="HOST",
                           help="the board's network name, HOST.local (default: the saved "
                                f"one, or {core.DEFAULT_HOSTNAME})")
        if name in ("run", "flash", "monitor"):
            p.add_argument("--port", metavar="PORT",
                           help="the board's serial port, e.g. COM5 or /dev/ttyUSB0 (ESP32 "
                                "targets; needed when none or several are found)")
        if name in ("run", "monitor"):
            p.add_argument("--seconds", type=float, default=30, help="how long to show output")
            p.add_argument("--emulate", action="store_true",
                           help="run the firmware in an emulator (QEMU, Renode or picoem) "
                                "instead of on a board")
        p.add_argument("--ota", action="store_true",
                       help="over WiFi instead of USB, to a board running a networked program "
                            "(see Networking in the docs)")
        p.add_argument("--host", metavar="ADDR",
                       help="with --ota: the board's address or name (default NAME.local)")
    p = sub.add_parser("new", help="start a project folder with a main.goose")
    p.add_argument("name")
    p.add_argument("--example", help="copy one of the bundled examples (hello, blink, sieve, threads, ...)")
    p.add_argument("--target", choices=core.TARGETS, default=os.environ.get("MG_TARGET"),
                   help="the board the folder's VS Code tasks build for (default s3, "
                        "or esp32 for an example with a circuit)")
    p = sub.add_parser("vscode", help="VS Code tasks and Goose settings for a program's folder")
    p.add_argument("src", type=Path, nargs="?", default=Path("main.goose"),
                   help="the .goose file with main() (default main.goose)")
    p.add_argument("--target", choices=core.TARGETS, default=os.environ.get("MG_TARGET", "s3"))
    p.add_argument("--force", action="store_true", help="replace .vscode files that differ")
    p = sub.add_parser("velxio", help="build for the Velxio browser simulator (velxio.dev)")
    p.add_argument("src", type=Path, help="the .goose file with main(); a diagram.json beside "
                                          "it becomes the circuit")
    p.add_argument("--out", type=Path, default=Path("velxio"),
                   help="where the firmware and circuit go (default ./velxio)")
    p.add_argument("--reserve", default="16K", help="bytes per data stack (default 16K)")
    p.add_argument("--debug", action="store_true", help="Goose range and overflow checks on")
    sub.add_parser("setup", help="download and verify the Goose compiler now")
    p = sub.add_parser("wifi", help="save the WiFi network the boards join (asks for its password)")
    p.add_argument("ssid", nargs="?", help="the network's name; leave out to show the saved one")
    p.add_argument("--name", metavar="HOST",
                   help=f"the boards' network name (default {core.DEFAULT_HOSTNAME})")
    p.add_argument("--open", action="store_true", help="the network has no password")
    p.add_argument("--forget", action="store_true", help="delete the saved network")
    p = sub.add_parser("ssh", help="a shell on a networked board, or one command (ls, cat, log, ...)")
    p.add_argument("command", nargs=argparse.REMAINDER, help="run this instead of a shell")
    p2 = sub.add_parser("sftp", help="the board's files over SFTP")
    p2.add_argument("-b", "--batch", metavar="FILE", help="sftp commands to run from FILE")
    for q in (p, p2):
        q.add_argument("--target", choices=[t for t, v in core.TARGETS.items()
                                            if v["console"] == "serial"],
                       default=os.environ.get("MG_TARGET", "s3"))
        q.add_argument("--host", metavar="ADDR",
                       help="the board's address or name (default NAME.local)")
    return ap


def cmd_wifi(a) -> None:
    if a.forget:
        if core.WIFI_FILE.exists():
            core.WIFI_FILE.unlink()
            print(f"forgot the network and the update key saved in {core.WIFI_FILE}\n"
                  "boards flashed with them take updates over WiFi only after a USB flash")
        else:
            print("no network saved")
        return
    if not a.ssid:
        w = core.wifi_settings()
        if not w.get("ssid"):
            sys.exit(f"no network saved: {core.command()} wifi YOUR-SSID")
        print(f"network: {w['ssid']}  ({'open' if not w.get('password') else 'password saved'})\n"
              f"board:   {w.get('hostname') or core.DEFAULT_HOSTNAME}.local\n"
              f"updates: {'signed with the saved key' if w.get('ota_key') else 'no key yet'}\n"
              f"saved in {core.WIFI_FILE}")
        return
    hostname = core.valid_hostname(a.name) if a.name else None
    password = ""
    if not a.open:
        password = os.environ.get("MG_WIFI_PASSWORD") or getpass.getpass(f"password for {a.ssid}: ")
        if not 8 <= len(password.encode()) <= 63:
            sys.exit("a WPA2 password is 8 to 63 characters (use --open for an open network)")
    path = core.save_wifi(a.ssid, password, hostname)
    core.ota_key()                         # made now, so every board flashed from here shares it
    print(f"saved {a.ssid} in {path}\nprograms that `import net;` (or build with --net) join it, "
          f"and then take updates over it: {core.command()} run FILE --ota")


def main(argv=None) -> None:
    a = build_parser().parse_args(argv)
    if a.cmd == "new":
        return cmd_new(a)
    if a.cmd == "setup":
        print(f"[mg] Goose compiler: {ensure_goose()}")
        note = core.path_note()
        if note:
            print(note)
        elif shutil.which("microgoose"):   # nothing to say in a checkout with no install
            print("[mg] the `microgoose` command is on PATH: ready")
        return
    if a.cmd == "wifi":
        return cmd_wifi(a)
    if a.cmd == "velxio":
        return cmd_velxio(a)
    if a.cmd == "vscode":
        return cmd_vscode(a)
    if a.cmd == "ssh":
        sys.exit(core.run_ssh(a.target, a.host, a.command))
    if a.cmd == "sftp":
        sys.exit(core.run_sftp(a.target, a.host, a.batch))
    rtt = core.TARGETS[a.target]["console"] == "rtt"
    usb = core.TARGETS[a.target]["console"] == "usb"
    if a.ota and (rtt or usb):
        sys.exit(f"--ota needs WiFi: the ESP32 targets, not {a.target}")
    if a.ota and getattr(a, "emulate", False):
        sys.exit("--ota sends the program to a board; --emulate runs it without one. Pick one.")
    if getattr(a, "port", None):
        if rtt:
            sys.exit(f"--port is for the ESP32 targets: {a.target}'s console comes over its "
                     "debug probe")
        os.environ["MG_PORT"] = a.port
    # Before the build: a missing board or emulator shouldn't cost one.
    if getattr(a, "emulate", False):
        core.emulator_for(a.target)
    elif a.cmd in ("run", "flash", "monitor") and usb:
        core.pico_port()
    elif a.cmd in ("run", "flash", "monitor") and not (rtt or a.ota):
        core.find_port()
    if a.cmd in ("build", "run"):
        core.emit(a.src.resolve(), core.parse_size(a.reserve), a.debug, a.target,
                  data=a.data, stdin=a.stdin, includes=a.include, net=a.net, name=a.name,
                  over_wifi=a.ota,
                  worker_reserve=core.parse_size(a.worker_reserve) if a.worker_reserve else 0,
                  worker_stack=core.parse_size(a.worker_stack) if a.worker_stack else 0,
                  stack_report=a.stack_report)
        core.pio(a.target, emulate=getattr(a, "emulate", False))
    if a.cmd == "build":
        return
    if a.ota:
        if a.cmd in ("flash", "run"):
            ip = core.ota_flash(a.target, a.host)
        else:                                  # monitor: restart it, as over USB
            ip = core.board_address(a.target, a.host)
            core.ota_restart(ip)
        if a.cmd in ("run", "monitor"):
            core.monitor_net(ip, a.seconds, until_end=a.cmd == "run", settle=1.5)
        return
    if a.cmd == "flash":
        if rtt:
            core.monitor(5, a.target, program=True)
        else:
            core.flash(a.target)
    if a.cmd == "run":
        if a.emulate:
            core.monitor(a.seconds, a.target, until_end=True, emulator=True)
            return
        if not rtt:
            core.flash(a.target, start=False)   # the monitor's reset starts it, once
        # the Pico's program starts when it's flashed, and waits for the monitor
        core.monitor(a.seconds, a.target, until_end=True, program=rtt, reset=not usb)
    if a.cmd == "monitor":
        core.monitor(a.seconds, a.target, until_end=a.emulate, emulator=a.emulate)
