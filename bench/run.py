#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
"""Run the benchmark suite on a board and keep everything it measured.

    python bench/run.py --target s3 --impl goose            # 3 boots
    python bench/run.py --target h7 --impl c --boots 5
    python bench/run.py --target esp32 --impl c --env esp32  # MG_PORT picks the board

One run builds the implementation once, flashes it once, then resets the
board --boots times and captures the whole suite each time, so the results
show variation within a boot (repetitions) and between boots. Everything
lands in bench/results/<run id>/:

    env.json      source revision, dirty files, compiler and framework
                  versions read from the ELF and PlatformIO's packages,
                  build flags, image sizes, host and board
    config/       the build configuration files as they were used
    boot<N>.txt   each boot's console as received (the home directory
                  shown as ~ here and in every saved file)
    samples.json  every value each boot printed, per benchmark, and what
                  shows that console bytes were lost ("damage", see parse)
    summary.json  statistics per benchmark (bench/stats.py)

docs/benchmarks/methodology.md says what each benchmark measures.
"""
import argparse
import datetime
import hashlib
import json
import os
import platform
import re
import shutil
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from bench import stats  # noqa: E402
from microgoose import __version__ as MG_VERSION  # noqa: E402
from microgoose import core as mg  # noqa: E402
from microgoose.goose import GOOSE_VERSION  # noqa: E402

BENCH = ROOT / "bench"
RESULTS = BENCH / "results"
PIO_PKGS = mg.PIO_HOME / "packages"

# Each implementation: how to build it and where its project is, per target.
# The C projects copy MicroGoose's clocks, compiler settings and RTOS
# configuration; methodology.md lists what differs and why.
IMPLS = {
    "goose": {"source": BENCH / "goose/bench.goose"},
    "c": {"project": {"s3": BENCH / "c/esp", "esp32": BENCH / "c/esp", "h7": BENCH / "c/h7",
                      "pico2w": BENCH / "c/rp2350"},
          "env": {"s3": "esp32s3", "esp32": "esp32", "h7": "h743", "pico2w": "pico2w"}},
    # the H7 C build with the hardware FPU, which MicroGoose's H7 build doesn't use
    "c-fpu": {"project": {"h7": BENCH / "c/h7"}, "env": {"h7": "h743_fpu"}},
    # Rust on Embassy, built with cargo (see cargo_build)
    "rust": {"project": {"h7": BENCH / "rust/h7", "s3": BENCH / "rust/esp", "esp32": BENCH / "rust/esp"},
             "cargo": {"h7": [], "s3": ["--features", "esp32s3", "--target", "xtensa-esp32s3-none-elf"],
                       "esp32": ["--features", "esp32", "--target", "xtensa-esp32-none-elf"]},
             "chip": {"s3": "esp32s3", "esp32": "esp32"},
             "elf": {"h7": "target/thumbv7em-none-eabihf/release/bench-h7",
                     "s3": "target/xtensa-esp32s3-none-elf/release/bench-esp",
                     "esp32": "target/xtensa-esp32-none-elf/release/bench-esp"}},
    # Go built with TinyGo, on its default scheduler (see tinygo_build)
    "tinygo": {"project": {t: BENCH / "tinygo" for t in ("s3", "esp32", "h7")},
               "args": {"s3": ["-target", "esp32s3-generic", "-serial", "uart"],
                        "esp32": ["-target", "esp32-generic"],
                        "h7": ["-target", "h7/devebox-h743.json", "-serial", "rtt"]}},
    # the same on the S3 with TinyGo's multicore scheduler
    "tinygo-cores": {"project": {"s3": BENCH / "tinygo"},
                     "args": {"s3": ["-target", "esp32s3-generic", "-serial", "uart",
                                     "-scheduler", "cores"]}},
}
for _impl in ("micropython", "micropython-native"):
    # MicroPython built from its release with the suite frozen in as main.py
    # (see micropython_build); -native compiles the workloads with
    # @micropython.native
    IMPLS[_impl] = {"project": {t: BENCH / "micropython" for t in ("s3", "esp32", "h7")}}
TINYGO_FILES = ["bench/tinygo/go.mod", "bench/tinygo/main.go", "bench/tinygo/sched_tasks.go",
                "bench/tinygo/sched_cores.go"]
# Where the ROM loads a whole-flash image from (bootloader first): TinyGo's
# image and MicroPython's firmware.bin both start with the bootloader.
TINYGO_FLASH_AT = {"s3": "0x0", "esp32": "0x1000"}

# MicroPython: the release, the ESP-IDF version its esp32 port recommends,
# and the board each target builds (MicroPython's own on the ESP32s, ours on
# the H7: MicroPython has no DevEBox board).
MPY = {"tag": "v1.29.0", "idf": "v5.5.2",
       "port": {"s3": "esp32", "esp32": "esp32", "h7": "stm32"},
       "board": {"s3": ["BOARD=ESP32_GENERIC_S3", "BOARD_VARIANT=SPIRAM_OCT"],
                 "esp32": ["BOARD=ESP32_GENERIC"],
                 "h7": ["BOARD_DIR={bench}/micropython/boards/DEVEBOX_H743"]}}
MPY_BOARD_H7 = ["bench/micropython/boards/DEVEBOX_H743/mpconfigboard.h",
                "bench/micropython/boards/DEVEBOX_H743/mpconfigboard.mk",
                "bench/micropython/boards/DEVEBOX_H743/stm32h7xx_hal_conf.h"]

# The files that decide how a build runs, kept with its results.
CONFIG_FILES = {
    "goose": {"s3": ["firmware/platformio.ini", "firmware/sdkconfig.esp32s3",
                     "components/microgoose/CMakeLists.txt"],
              "esp32": ["firmware/platformio.ini", "firmware/sdkconfig.esp32",
                        "components/microgoose/CMakeLists.txt"],
              "h7": ["ports/stm32h7/platformio.ini", "ports/stm32h7/include/FreeRTOSConfig.h",
                     "ports/stm32h7/freertos.py", "ports/stm32h7/hardfloat.py"],
              "pico2w": ["ports/rp2350/platformio.ini", "ports/rp2350/include/FreeRTOSConfig.h"]},
    "c": {"s3": ["bench/c/esp/platformio.ini", "bench/c/esp/sdkconfig.esp32s3",
                 "bench/c/bench.c", "bench/c/bench_local.h", "bench/c/esp/src/port_esp.c"],
          "esp32": ["bench/c/esp/platformio.ini", "bench/c/esp/sdkconfig.esp32",
                    "bench/c/bench.c", "bench/c/bench_local.h", "bench/c/esp/src/port_esp.c"],
          "h7": ["bench/c/h7/platformio.ini", "bench/c/h7/include/FreeRTOSConfig.h",
                 "bench/c/bench.c", "bench/c/bench_local.h", "bench/c/h7/src/port_h7.c"],
          "pico2w": ["bench/c/rp2350/platformio.ini", "bench/c/rp2350/include/FreeRTOSConfig.h",
                     "bench/c/bench.c", "bench/c/bench_local.h", "bench/c/rp2350/src/port_rp2350.c"]},
    "c-fpu": {"h7": ["bench/c/h7/platformio.ini", "bench/c/h7/include/FreeRTOSConfig.h",
                     "bench/c/h7/hardfloat.py", "bench/c/bench.c", "bench/c/bench_local.h",
                     "bench/c/h7/src/port_h7.c"]},
    "rust": {"h7": ["bench/rust/h7/Cargo.toml", "bench/rust/h7/Cargo.lock",
                    "bench/rust/h7/.cargo/config.toml", "bench/rust/h7/memory.x",
                    "bench/rust/h7/src/main.rs", "bench/rust/common/src/lib.rs",
                    "bench/rust/common/src/suite.rs"],
             **{t: ["bench/rust/esp/Cargo.toml", "bench/rust/esp/Cargo.lock",
                    "bench/rust/esp/.cargo/config.toml", "bench/rust/esp/rust-toolchain.toml",
                    "bench/rust/esp/src/main.rs", "bench/rust/common/src/lib.rs",
                    "bench/rust/common/src/suite.rs"] for t in ("s3", "esp32")}},
}
CONFIG_FILES["tinygo"] = {
    "s3": [*TINYGO_FILES, "bench/tinygo/board_xtensa.go", "bench/tinygo/board_esp32s3.go"],
    "esp32": [*TINYGO_FILES, "bench/tinygo/board_xtensa.go", "bench/tinygo/board_esp32.go"],
    "h7": [*TINYGO_FILES, "bench/tinygo/board_h7.go", "bench/tinygo/h7/board_devebox_h743.go",
           "bench/tinygo/h7/devebox-h743.json"]}
CONFIG_FILES["tinygo-cores"] = {"s3": CONFIG_FILES["tinygo"]["s3"]}
for _impl in ("micropython", "micropython-native"):
    # main.py and manifest.py as frozen, and the ESP32s' generated sdkconfig
    CONFIG_FILES[_impl] = {
        t: [f"build/micropython/{_impl}-{t}/{f}" for f in ("main.py", "manifest.py", "sdkconfig")]
        + (["bench/micropython/rtt.py", *MPY_BOARD_H7] if t == "h7" else []) for t in ("s3", "esp32", "h7")}
ONLY = ("compute", "threads", "scaling", "timers", "pins", "events", "faults")   # events: timers and pins

_HOME = Path.home()
# as Windows, Python and WSL (/mnt/c/...) write it
_HOMES = sorted({str(_HOME), _HOME.as_posix(), str(_HOME).replace("\\", "\\\\"),
                 *([f"/mnt/{_HOME.drive[0].lower()}{_HOME.as_posix()[2:]}"] if _HOME.drive else [])},
                key=len, reverse=True)


def scrub(text: str) -> str:
    """Saved text with the home directory as ~: logs carry absolute paths,
    and a user name is nobody else's business."""
    for h in _HOMES:
        text = text.replace(h, "~")
    return text


LINE = re.compile(r"^@(meta|v|check|heap|done)\b ?(.*)$")
# What a boot is counted against. The console doesn't say how many samples
# are coming, so the harness has to know: each benchmark's count, from the
# suite's parameters (REPS, PING_ROUNDS * 5, SPAWN_N, TIMER_TICKS, PIN_EDGES and FAULT_N
# in bench/goose/bench.goose, the same in every implementation; a test holds
# this table to that file), the one unit, and the values a line holds.
TIMERS = ("timer_idle_gap", "timer_idle_wake", "timer_busy_gap", "timer_busy_wake")
PINS = ("pin_idle_gap", "pin_idle_wake", "pin_busy_gap", "pin_busy_wake")
EVENTS = TIMERS + PINS      # a missed event is counted in the check, not sampled
COUNTS = {**dict.fromkeys(("clock_1000", "crc32", "heapsort", "mandel_f64", "mandel_f32",
                           "matmul_f32", "queue_2000", "scale_1w", "scale_2w", "scale_4w",
                           "scale_main"), 15),
          "pingpong": 1000, "spawn_wait": 50, **dict.fromkeys(TIMERS, 1000),
          **dict.fromkeys(PINS, 1000),
          "fault_contained": 20}
UNITS = ("us",)
PER_LINE = 20
INT = re.compile(r"-?\d+")
SIZE =re.compile(r"(RAM|Flash):\s+\[.*?\]\s+[\d.]+% \(used (\d+) bytes from (\d+) bytes\)")


def git(*args) -> str:
    r = subprocess.run(["git", *args], cwd=ROOT, capture_output=True, text=True)
    return r.stdout.rstrip()   # not strip(): a status line can start with a space


def toolchain_strings(elf: Path) -> list[str]:
    """The compiler and linker identification strings in the ELF's .comment
    section and elsewhere: what actually built the image."""
    data = elf.read_bytes()
    found = re.findall(rb"(?:GCC: |rustc version |clang version |Linker: |TinyGo |MicroPython v)[ -~]{4,120}",
                       data)
    return sorted({f.decode("ascii", "replace") for f in found})


# Address windows the ESP32s read from flash through the cache: data and code
# (ESP32, ESP32-S3).
FLASH_MAPPED = [(0x3F400000, 0x3F800000), (0x400C2000, 0x40C00000),
                (0x3C000000, 0x3E000000), (0x42000000, 0x44000000)]


def elf_sizes(elf: Path) -> dict:
    """Flash and static RAM from a 32-bit little-endian ELF's sections, as
    `size` and PlatformIO count them: flash is what's stored (code,
    constants, initial data), static RAM what's writable (data, bss). Not
    counted as RAM: the dummy sections of esp-hal and ESP-IDF, which only
    reserve address space; .stack, the rest of RAM given to the stack; and
    sections the ESP32s map from flash, which ESP-IDF marks writable."""
    d = elf.read_bytes()
    shoff, = struct.unpack_from("<I", d, 0x20)
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", d, 0x2E)
    secs = [struct.unpack_from("<IIIIII", d, shoff + i * shentsize) for i in range(shnum)]
    names = secs[shstrndx][4]
    flash = ram = 0
    for name_off, typ, flags, addr, _, size in secs:
        name = d[names + name_off:d.index(b"\0", names + name_off)].decode("ascii", "replace")
        if not flags & 0x2 or "dummy" in name:             # SHF_ALLOC
            continue
        if typ != 8:                 # SHT_NOBITS takes no flash
            flash += size
        if flags & 0x1 and name != ".stack" and not any(lo <= addr < hi for lo, hi in FLASH_MAPPED):
            ram += size              # SHF_WRITE
    return {"flash": {"used": flash, "of": None}, "ram": {"used": ram, "of": None}}


def elf_symbol(elf: Path, name: str) -> int | None:
    """A symbol's address, from a 32-bit little-endian ELF's symbol table."""
    d = elf.read_bytes()
    shoff, = struct.unpack_from("<I", d, 0x20)
    shentsize, shnum = struct.unpack_from("<HH", d, 0x2E)
    secs = [struct.unpack_from("<IIIIIIIIII", d, shoff + i * shentsize) for i in range(shnum)]
    want = name.encode()
    for _, typ, _, _, off, size, link, _, _, ent in secs:
        if typ != 2:                 # SHT_SYMTAB
            continue
        stroff = secs[link][4]
        for o in range(off, off + size, ent):
            st_name, value = struct.unpack_from("<II", d, o)
            if d[stroff + st_name:d.index(b"\0", stroff + st_name)] == want:
                return value
    return None


def cargo_crates(proj: Path) -> dict:
    """The crate versions Cargo.lock pinned."""
    lock = proj / "Cargo.lock"
    if not lock.exists():
        return {}
    pairs = re.findall(r'name = "([^"]+)"\s+version = "([^"]+)"', lock.read_text(encoding="utf-8"))
    return dict(sorted(pairs))


def package_versions() -> dict:
    out = {}
    for d in sorted(PIO_PKGS.glob("*")):
        pj = d / "package.json"
        if pj.exists():
            try:
                out[d.name] = json.loads(pj.read_text(encoding="utf-8")).get("version")
            except (json.JSONDecodeError, OSError):
                pass
    return out


def board_usb(target: str) -> dict:
    console = mg.TARGETS[target]["console"]
    if console == "rtt":
        return {"probe": "ST-Link (OpenOCD, RTT console)"}
    from serial.tools import list_ports
    port = mg.pico_port() if console == "usb" else mg.find_port()
    if port is None:              # a Pico in BOOTSEL mode: no serial port until it runs
        return {"usb": "Pico in BOOTSEL mode"}
    for p in list_ports.comports():
        if p.device == port:      # no serial number: it names one physical board
            return {"port": port, "usb": f"{p.vid:04x}:{p.pid:04x}", "bridge": p.description}
    return {"port": port}


def goose_source(out: Path, only: str, prio_up: int = 0, busy: int = 1) -> Path:
    """The Goose source as built, kept with the results: bench.goose, with
    its ONLY, PRIO_UP and BUSY lines set for --only, --prio-up and --busy."""
    s = IMPLS["goose"]["source"].read_text(encoding="utf-8")
    for line, new in (('let ONLY = "";', f'let ONLY = "{only}";'),
                      ("let PRIO_UP = 0;", f"let PRIO_UP = {prio_up};"),
                      ("let BUSY = 1;", f"let BUSY = {busy};")):
        assert s.count(line) == 1, f"bench.goose must have exactly one `{line}` line"
        s = s.replace(line, new)
    dst = out / "bench.goose"
    dst.write_text(s, encoding="utf-8", newline="")
    return dst


C_LOCAL = ROOT / "bench/c/bench_local.h"


def c_local(only: str, prio_up: int = 0, busy: int = 1) -> None:
    """What one run sets for the C suite, in a header bench.c includes when
    it is there (git ignores it): --only's group, --prio-up and --busy.
    Written only when it changes, so a build that changes nothing compiles
    nothing."""
    lines = ["/* Written by bench/run.py for one run. */"]
    if only:
        lines.append(f"#define BENCH_ONLY {only}")
    if prio_up:
        lines.append(f"#define BENCH_PRIO_UP {prio_up}")
    if busy != 1:
        lines.append(f"#define BENCH_BUSY {busy}")
    text = "\n".join(lines) + "\n"
    if not C_LOCAL.exists() or C_LOCAL.read_text(encoding="utf-8") != text:
        C_LOCAL.write_text(text, encoding="utf-8", newline="\n")


def cargo_run(proj: Path, script: str) -> subprocess.CompletedProcess:
    """A shell script run in proj with cargo and espup's environment.
    BENCH_CARGO=wsl:<distro> runs it in WSL instead, with that distro's
    ~/.cargo: on Windows with Smart App Control on, the build scripts cargo
    compiles are unsigned programs the policy won't run."""
    how = os.environ.get("BENCH_CARGO", "")
    setup = ('[ -f ~/export-esp.sh ] && . ~/export-esp.sh; '
             'export PATH="$HOME/.cargo/bin:$HOME/.local/bin:$PATH"; ')
    if how.startswith("wsl:"):
        # on stdin: wsl.exe mangles a $ in its command line
        drive, rest = proj.resolve().drive, proj.resolve().as_posix()[2:]
        cmd = ["wsl.exe", "-d", how[4:], "--", "bash", "-ls"]
        script = f"cd '/mnt/{drive[0].lower()}{rest}' && {setup}{script}"
    else:
        cmd = ["bash", "-ls"]
        script = setup + script
    return subprocess.run(cmd, cwd=proj, input=script, capture_output=True, text=True,
                          encoding="utf-8", errors="replace")


def cargo_build(target: str) -> tuple[subprocess.CompletedProcess, Path]:
    """Builds the Rust suite for target; for an ESP32, also its merged flash
    image (bootloader, partition table, app) beside the ELF."""
    impl = IMPLS["rust"]
    proj, elf = impl["project"][target], impl["elf"][target]
    script = "rustc --version && cargo build --release " + " ".join(impl["cargo"][target])
    if target in impl["chip"]:
        script += (f" && espflash --version && espflash save-image --chip {impl['chip'][target]}"
                   f" --merge --flash-size 4mb {elf} {elf}.merged.bin")
    return cargo_run(proj, script), proj / elf


def tinygo_env() -> dict:
    """The environment TinyGo runs in: BENCH_TINYGO and BENCH_GO, when set,
    name the bin directories of TinyGo and Go; otherwise both come from PATH."""
    env = dict(os.environ)
    extra = [os.environ[v] for v in ("BENCH_TINYGO", "BENCH_GO") if os.environ.get(v)]
    env["PATH"] = os.pathsep.join([*extra, env.get("PATH", "")])
    return env


def which(env: dict, name: str) -> str:
    """name's executable on env's PATH (Windows looks on this process's own)."""
    exe = shutil.which(name, path=env["PATH"])
    if not exe:
        sys.exit(f"{name} not found: put it on PATH or set BENCH_{name.upper()} to its bin directory")
    return exe


def tinygo_root(env: dict) -> Path:
    """A TinyGo tree with the DevEBox H743's board file added to its machine
    package, in build/: TinyGo has no board file for the board. Everything
    but src/machine links to the installed tree; src/machine is copied."""
    r = subprocess.run([which(env, "tinygo"), "env", "TINYGOROOT"], env=env, capture_output=True,
                       text=True, check=True)
    real = Path(r.stdout.strip())
    root = ROOT / "build" / "tinygo-root"
    stamp = root / "from.txt"
    if not stamp.exists() or stamp.read_text(encoding="utf-8") != str(real):
        if root.exists():
            unlink_tree(root)
        (root / "src").mkdir(parents=True)
        for d in real.iterdir():
            if d.is_dir() and d.name != "src":
                link_dir(d, root / d.name)
        for d in (real / "src").iterdir():
            if d.name == "machine":
                shutil.copytree(d, root / "src/machine")
            elif d.is_dir():
                link_dir(d, root / "src" / d.name)
            else:
                shutil.copy2(d, root / "src" / d.name)
        stamp.write_text(str(real), encoding="utf-8")
    board = BENCH / "tinygo/h7/board_devebox_h743.go"
    shutil.copy2(board, root / "src/machine" / board.name)
    return root


def link_dir(src: Path, dst: Path) -> None:
    """dst as a link to the directory src: a junction on Windows, which
    needs no administrator, a symlink elsewhere."""
    if os.name == "nt":
        import _winapi
        _winapi.CreateJunction(str(src), str(dst))
    else:
        dst.symlink_to(src, target_is_directory=True)


def unlink_tree(root: Path) -> None:
    """Removes a tree made by tinygo_root, removing its links without
    following them into the TinyGo installation they point to."""
    for p in root.iterdir():
        if p.is_symlink() or (os.name == "nt" and p.is_junction()):
            p.unlink() if p.is_symlink() else os.rmdir(p)
        elif p.is_dir():
            unlink_tree(p)
        else:
            p.unlink()
    root.rmdir()


def tinygo_build(impl: str, target: str) -> tuple[subprocess.CompletedProcess, Path]:
    """Builds the Go suite with TinyGo at -opt=2, its setting for speed (its
    default, -opt=z, is for size); for an ESP32, also the flash image
    beside the ELF."""
    proj = IMPLS[impl]["project"][target]
    env = tinygo_env()
    if target == "h7":
        env["TINYGOROOT"] = str(tinygo_root(env))
    elf = proj / "build" / f"bench-{impl}-{target}.elf"
    elf.parent.mkdir(exist_ok=True)
    args = ["-opt", "2", *IMPLS[impl]["args"][target], "."]
    cmds = [["tinygo", "version"], ["go", "version"], ["tinygo", "build", "-o", str(elf), *args]]
    if target in TINYGO_FLASH_AT:
        cmds.append(["tinygo", "build", "-o", str(elf.with_suffix(".bin")), *args])
    logs, r = [], None
    for c in cmds:
        r = subprocess.run([which(env, c[0]), *c[1:]], cwd=proj, env=env, capture_output=True, text=True,
                           encoding="utf-8", errors="replace")
        logs.append(f"$ {' '.join(c)}\n{r.stdout}{r.stderr}")
        if r.returncode:
            break
    r.stdout, r.stderr = "".join(logs), ""
    return r, elf


def posix_path(p: Path, wsl: bool) -> str:
    """p as the shell that builds sees it: /mnt/c/... in WSL."""
    p = p.resolve()
    return f"/mnt/{p.drive[0].lower()}{p.as_posix()[2:]}" if wsl else p.as_posix()


def posix_run(script: str, how: str) -> subprocess.CompletedProcess:
    """A bash script, run locally or, for how = wsl:<distro>, in WSL. The
    script goes on stdin, as bytes: wsl.exe mangles a $ in its command line,
    and text mode on Windows would end each line with a CR bash keeps."""
    cmd = ["wsl.exe", "-d", how[4:], "--", "bash", "-ls"] if how.startswith("wsl:") else ["bash", "-ls"]
    r = subprocess.run(cmd, input=script.encode(), capture_output=True)
    return subprocess.CompletedProcess(r.args, r.returncode, r.stdout.decode("utf-8", "replace"),
                                       r.stderr.decode("utf-8", "replace"))


def micropython_stage(impl: str, target: str) -> Path:
    """What the firmware freezes, in build/micropython/<impl>-<target>/:
    bench.py as main.py (with @micropython.native for -native), rtt.py on
    the H7, and the manifest, which adds them to the board's own."""
    stage = ROOT / "build/micropython" / f"{impl}-{target}"
    stage.mkdir(parents=True, exist_ok=True)
    src = (BENCH / "micropython/bench.py").read_text(encoding="utf-8")
    if impl == "micropython-native":
        assert src.count("\n# @native\n") and src.count("NATIVE = False") == 1
        src = src.replace("\n# @native\n", "\n@micropython.native\n")
        src = src.replace("NATIVE = False", "NATIVE = True")
    (stage / "main.py").write_text(src, encoding="utf-8", newline="\n")
    mods = ["main.py"]
    if target == "h7":
        shutil.copy(BENCH / "micropython/rtt.py", stage / "rtt.py")   # a new mtime, so make rebuilds
        mods.append("rtt.py")
    (stage / "manifest.py").write_text('include("$(PORT_DIR)/boards/manifest.py")\n'
                                       + "".join(f'module("{m}")\n' for m in mods),
                                       encoding="utf-8", newline="\n")
    return stage


def micropython_build(impl: str, target: str) -> tuple[subprocess.CompletedProcess, Path]:
    """Builds MicroPython's release for the board with the suite frozen in,
    in a POSIX shell: BENCH_MICROPYTHON=wsl:<distro> builds in WSL. The
    MicroPython tree is BENCH_MPY_SRC (default ~/mpy/micropython) and
    ESP-IDF is BENCH_IDF (default ~/mpy/esp-idf); each is cloned at its
    pinned version if it isn't there, and refused if it's at another."""
    stage = micropython_stage(impl, target)
    how = os.environ.get("BENCH_MICROPYTHON", "")
    wsl = how.startswith("wsl:")
    port, tag, idf = MPY["port"][target], MPY["tag"], MPY["idf"]
    board = " ".join(b.format(bench=posix_path(BENCH, wsl)) for b in MPY["board"][target])
    out, st = f"$HOME/mpy/build/{impl}-{target}", posix_path(stage, wsl)
    sh = ["set -e",
          'M="${BENCH_MPY_SRC:-$HOME/mpy/micropython}"',
          f'[ -d "$M" ] || git clone -q --depth 1 --branch {tag} '
          'https://github.com/micropython/micropython.git "$M"',
          'cd "$M"',
          f'[ "$(git describe --tags --exact-match)" = "{tag}" ] || {{ echo "$M is not at {tag}"; exit 1; }}',
          'echo "micropython $(git describe --tags --dirty)"',
          "make -s -C mpy-cross >/dev/null"]
    if port == "esp32":
        sh += ['I="${BENCH_IDF:-$HOME/mpy/esp-idf}"',
               f'[ -d "$I" ] || {{ git clone -q --depth 1 -b {idf} --recursive --shallow-submodules '
               'https://github.com/espressif/esp-idf.git "$I" && "$I/install.sh" esp32,esp32s3; }',
               f'[ "$(git -C "$I" describe --tags)" = "{idf}" ] || {{ echo "$I is not at {idf}"; exit 1; }}',
               '. "$I/export.sh" >/dev/null',
               'echo "esp-idf $(git -C "$I" describe --tags)"',
               "xtensa-esp-elf-gcc --version | head -1"]
    else:
        sh.append("arm-none-eabi-gcc --version | head -1")
    sh += [f"make -C ports/{port} {board} submodules >/dev/null",
           f'make -C ports/{port} -j"$(nproc)" {board} BUILD="{out}" FROZEN_MANIFEST="{st}/manifest.py"']
    elf = "micropython.elf" if port == "esp32" else "firmware.elf"
    sh += [f'cp "{out}/{elf}" "{st}/firmware.elf"', f'cp "{out}/firmware.bin" "{st}/firmware.bin"']
    if port == "esp32":
        sh.append(f'cp "{out}/sdkconfig" "{st}/sdkconfig"')
    return posix_run("\n".join(sh) + "\n", how), stage / "firmware.elf"


def build(impl: str, target: str, reserve: int, src: Path | None = None,
          out: Path | None = None, worker_reserve: int = 0, only: str = "",
          worker_stack: int = 0, prio_up: int = 0, busy: int = 1) -> tuple[Path, str, Path]:
    """Builds; returns the ELF, the build log and the project directory.
    `only` is for C, whose suite takes its group as a definition (BENCH_ONLY)
    in a header this writes; Goose's is in `src`."""
    if impl == "rust":
        proj = IMPLS[impl]["project"][target]
        r, elf = cargo_build(target)
    elif impl.startswith("tinygo"):
        proj = IMPLS[impl]["project"][target]
        r, elf = tinygo_build(impl, target)
    elif impl.startswith("micropython"):
        proj = IMPLS[impl]["project"][target]
        r, elf = micropython_build(impl, target)
    elif impl == "goose":
        mg.ensure_goose()
        mg.emit(src, reserve, False, target, worker_reserve=worker_reserve,
                worker_stack=worker_stack)
        r = mg.pio(target, capture=True)
        proj, elf = mg.TARGETS[target]["project"], mg.elf(target)
    else:
        proj = IMPLS[impl]["project"][target]
        env = IMPLS[impl]["env"][target]
        if impl.startswith("c"):
            c_local(only, prio_up, busy)
        r = subprocess.run([sys.executable, "-m", "platformio", "run", "-d", str(proj), "-e", env],
                           capture_output=True, text=True, encoding="utf-8", errors="replace")
        elf = proj / ".pio/build" / env / "firmware.elf"
    log = r.stdout + r.stderr
    if r.returncode:
        if out:
            (out / "build.log").write_text(scrub(log), encoding="utf-8")
        sys.stdout.write(log[-3000:])
        sys.exit(f"{impl} build for {target} failed")
    return elf, log, proj


def flash(impl: str, target: str, proj: Path, elf: Path) -> None:
    """ESP32s and the Pico: flash over USB now. The H7 flashes inside its
    first RTT session."""
    if mg.TARGETS[target]["console"] == "rtt":
        return
    if mg.TARGETS[target]["console"] == "usb":
        # picotool, from BOOTSEL mode, as `mg flash` does (core.flash_usb)
        port = mg.pico_port()
        if port:
            mg.pico_to_bootsel(port)
        r = subprocess.run([sys.executable, "-m", "platformio", "run", "-d", str(proj), "-e",
                            IMPLS[impl]["env"][target] if impl != "goose" else mg.TARGETS[target]["env"],
                            "-t", "nobuild", "-t", "upload"],
                           capture_output=True, text=True, encoding="utf-8", errors="replace")
        if r.returncode:
            sys.stdout.write((r.stdout + r.stderr)[-3000:])
            sys.exit("flashing failed")
        return
    tool = PIO_PKGS / "tool-esptool" / ("esptool.exe" if os.name == "nt" else "esptool")
    chip = {"s3": "esp32s3", "esp32": "esp32"}[target]
    if impl == "rust":
        r = subprocess.run([str(tool), "--chip", chip, "--port", mg.find_port(),
                            "--baud", "921600", "write-flash", "0x0", f"{elf}.merged.bin"],
                           capture_output=True, text=True, encoding="utf-8", errors="replace")
    elif impl.startswith(("tinygo", "micropython")):
        r = subprocess.run([str(tool), "--chip", chip, "--port", mg.find_port(), "--baud", "921600",
                            "write-flash", TINYGO_FLASH_AT[target], str(elf.with_suffix(".bin"))],
                           capture_output=True, text=True, encoding="utf-8", errors="replace")
    elif impl == "goose":
        r = mg.pio(target, "-t", "upload", "--upload-port", mg.find_port(), capture=True,
                   env={"MG_UPLOAD_AFTER": "no-reset"})
    else:
        r = subprocess.run([sys.executable, "-m", "platformio", "run", "-d", str(proj), "-e",
                            IMPLS[impl]["env"][target], "-t", "upload", "--upload-port", mg.find_port()],
                           capture_output=True, text=True, encoding="utf-8", errors="replace")
    if r.returncode:
        sys.stdout.write((r.stdout + r.stderr)[-3000:])
        sys.exit("flashing failed")


def capture(target: str, elf: Path, seconds: float, program: bool, reset: bool = True) -> str:
    """One boot's console, from reset to @done (or the timeout). reset=False:
    the program was just flashed and has started (the Pico's waits for the
    console), so it isn't restarted."""
    marks, rtt_at = mg.END_MARKS, mg.RTT_AT
    mg.END_MARKS = (*marks, "\n@done")
    elf_fn = mg.elf
    mg.elf = lambda t: elf          # openocd_rtt programs mg.elf(target)
    if mg.TARGETS[target]["console"] == "rtt":
        # TinyGo's control block is an ordinary global; the C and Rust
        # builds put theirs at the start of DTCM
        mg.RTT_AT = elf_symbol(elf, "_SEGGER_RTT") or rtt_at
    try:
        return mg.monitor(seconds, target, until_end=True, echo=False, program=program, reset=reset)
    finally:
        mg.END_MARKS, mg.elf, mg.RTT_AT = marks, elf_fn, rtt_at


def parse(raw: str) -> dict:
    """A boot's protocol lines: meta, samples per benchmark, checks, heap.

    "damage" lists what shows that console bytes were lost on the way, and
    is empty for a boot that arrived whole:

    - a protocol line that isn't one the suite prints. A `@v` line counts
      only if it names a benchmark in COUNTS, has a unit in UNITS and holds
      1 to PER_LINE integers. Any other gives no samples, so a cut line
      never becomes a benchmark of its own;
    - a benchmark with samples and no `@check` line;
    - a benchmark whose samples aren't as many as COUNTS says. A timer's
      missed ticks (its `@check`) give no samples, so it may be short by
      that many. A benchmark with no samples and no `@check` wasn't run, or
      the boot ended before it, and isn't counted.

    A lost piece that leaves whole lines and the right counts isn't seen:
    a digit gone from inside one value, or a benchmark that left no line at
    all, its `@check` included.
    """
    out = {"meta": {}, "samples": {}, "unit": {}, "check": {}, "heap": {}, "done": False,
           "damage": []}
    for no, line in enumerate(raw.replace("\r\n", "\n").split("\n"), 1):
        m = LINE.match(line.strip())
        if not m:
            continue
        kind, rest = m.group(1), m.group(2).split()
        if kind == "done":
            out["done"] = True
        elif kind == "meta" and rest:
            out["meta"][rest[0]] = " ".join(rest[1:])
        elif (kind == "v" and len(rest) >= 2 and rest[0] in COUNTS and rest[1] in UNITS
              and 1 <= len(rest) - 2 <= PER_LINE and all(INT.fullmatch(x) for x in rest[2:])):
            out["unit"][rest[0]] = rest[1]
            out["samples"].setdefault(rest[0], []).extend(int(x) for x in rest[2:])
        elif kind == "check" and len(rest) >= 2:
            out["check"][rest[0]] = rest[1]
        elif kind == "heap" and len(rest) >= 2 and INT.fullmatch(rest[1]):
            out["heap"][rest[0]] = int(rest[1])
        else:
            text = line.strip()
            out["damage"].append(f"line {no}: not a line the suite prints: "
                                 f"{text if len(text) <= 60 else text[:60] + '...'}")
    for name, want in COUNTS.items():
        # the timers' and pins' check is under the run's name: timer_idle for timer_idle_gap
        group = name.rsplit("_", 1)[0] if name in EVENTS else name
        check, got = out["check"].get(group), len(out["samples"].get(name, []))
        if check is None and not got:
            continue
        if check is None:
            out["damage"].append(f"{name}: no @check line")
        least = max(0, want - int(check)) if name in EVENTS and (check or "").isdigit() else want
        if got < least:
            out["damage"].append(f"{name}: {got} samples, {least - got} short of {least}")
        elif got > want:
            out["damage"].append(f"{name}: {got} samples, {got - want} more than {want}")
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--target", choices=mg.TARGETS, required=True)
    ap.add_argument("--impl", choices=IMPLS, required=True)
    ap.add_argument("--boots", type=int, default=3)
    ap.add_argument("--seconds", type=float, default=None,
                    help="per boot, at most (default 180; 1800 for MicroPython, 16 min a boot on the WROOM)")
    ap.add_argument("--reserve", default="16K", help="Goose data stacks (as mg build)")
    ap.add_argument("--worker-reserve", default="",
                    help="Goose workers' data stacks (as mg build; default: as --reserve)")
    ap.add_argument("--worker-stack", default="",
                    help="Goose workers' native stacks (as mg build; default: the board's 16K)")
    ap.add_argument("--label", default="", help="appended to the run id")
    ap.add_argument("--only", choices=ONLY, default="",
                    help="one group of benchmarks (Goose and C): for boards short of memory, "
                    "and for a group newer than an implementation's full run")
    ap.add_argument("--prio-up", type=int, default=0, choices=range(0, 4),
                    help="the main program's priority, in steps above its workers' (Goose and C)")
    ap.add_argument("--busy", type=int, default=1, choices=range(1, 5),
                    help="how many workers spin beside timer_busy and pin_busy (Goose and C)")
    ap.add_argument("--no-build", action="store_true", help="reuse the last build")
    ap.add_argument("--dir", default="", help="a folder under bench/results for runs that aren't "
                    "part of the published tables (experiments); the report reads only the top level")
    a = ap.parse_args()
    if a.impl != "goose" and a.target not in IMPLS[a.impl]["project"]:
        sys.exit(f"--impl {a.impl} has no build for --target {a.target}")
    if a.only and a.impl not in ("goose", "c", "c-fpu"):
        sys.exit("--only is for the Goose and C implementations")
    if (a.prio_up or a.busy != 1) and a.impl not in ("goose", "c", "c-fpu"):
        sys.exit("--prio-up and --busy are for the Goose and C implementations")
    if (a.prio_up or a.busy != 1) and not a.dir:
        sys.exit("--prio-up and --busy runs aren't part of the published tables: give them a --dir")
    if a.only and not a.label:
        a.label = a.only
    if a.seconds is None:
        a.seconds = 1800 if a.impl.startswith("micropython") else 180

    rev = git("rev-parse", "HEAD")
    # Changed sources make a run dirty; results from earlier runs don't.
    dirty = [line[3:] for line in git("status", "--porcelain", "-uall").splitlines()
             if not line[3:].startswith("bench/results/")]
    stamp = datetime.datetime.now(datetime.timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    run_id = f"{stamp}-{a.target}-{a.impl}-{rev[:7]}{'-' + a.label if a.label else ''}"
    out = RESULTS / a.dir / run_id
    (out / "config").mkdir(parents=True)

    if a.no_build:
        proj = IMPLS[a.impl].get("project", {}).get(a.target) or mg.TARGETS[a.target]["project"]
        env = IMPLS[a.impl].get("env", {}).get(a.target) or mg.TARGETS[a.target]["env"]
        elf, log = proj / ".pio/build" / env / "firmware.elf", ""
        if a.impl == "rust":
            elf = proj / IMPLS["rust"]["elf"][a.target]
        elif a.impl.startswith("tinygo"):
            elf = proj / "build" / f"bench-{a.impl}-{a.target}.elf"
        elif a.impl.startswith("micropython"):
            elf = ROOT / "build/micropython" / f"{a.impl}-{a.target}" / "firmware.elf"
    else:
        src = goose_source(out, a.only, a.prio_up, a.busy) if a.impl == "goose" else None
        elf, log, proj = build(a.impl, a.target, mg.parse_size(a.reserve), src, out,
                               mg.parse_size(a.worker_reserve) if a.worker_reserve else 0, a.only,
                               mg.parse_size(a.worker_stack) if a.worker_stack else 0,
                               a.prio_up, a.busy)
    (out / "build.log").write_text(scrub(log), encoding="utf-8")
    sizes = {k.lower(): {"used": int(u), "of": int(t)} for k, u, t in SIZE.findall(log)}

    binf = elf.with_suffix(".bin")
    env_info = {
        "run_id": run_id, "utc": stamp, "target": a.target, "impl": a.impl,
        "source": {"rev": rev, "describe": git("describe", "--tags", "--always", "--dirty"),
                   "dirty_files": dirty},
        "microgoose": MG_VERSION, "goose": GOOSE_VERSION if a.impl == "goose" else None,
        "reserve": a.reserve if a.impl == "goose" else None,
        "worker_reserve": (a.worker_reserve or None) if a.impl == "goose" else None,
        "worker_stack": (a.worker_stack or None) if a.impl == "goose" else None,
        "only": a.only or None,
        "prio_up": a.prio_up, "busy": a.busy,
        "elf": {"path": elf.relative_to(ROOT).as_posix(),
                "sha256": hashlib.sha256(elf.read_bytes()).hexdigest(),
                "toolchain": toolchain_strings(elf)},
        "image": {"pio": sizes, "bin_bytes": binf.stat().st_size if binf.exists() else None,
                  "elf_sections": None if a.impl == "goose" or a.impl.startswith("c") else elf_sizes(elf)},
        "packages": package_versions(),
        "crates": cargo_crates(proj) if a.impl == "rust" else None,
        "micropython_build": ({"release": MPY["tag"], "board": MPY["board"][a.target],
                               "esp_idf": MPY["idf"] if MPY["port"][a.target] == "esp32" else None}
                              if a.impl.startswith("micropython") else None),
        "host": {"os": platform.platform(), "python": platform.python_version()},
        "board": board_usb(a.target),
        "boots": a.boots,
    }
    for f in CONFIG_FILES[a.impl][a.target]:
        src = ROOT / f
        if src.exists():
            dst = out / "config" / f.replace("/", "__")
            dst.write_text(scrub(src.read_text(encoding="utf-8", errors="replace")), encoding="utf-8")
    (out / "env.json").write_text(json.dumps(env_info, indent=2), encoding="utf-8")

    if not a.no_build:
        flash(a.impl, a.target, proj, elf)
    boots = []
    for b in range(a.boots):
        first = b == 0 and not a.no_build
        program = mg.TARGETS[a.target]["console"] == "rtt" and first
        just_flashed = mg.TARGETS[a.target]["console"] == "usb" and first
        raw = capture(a.target, elf, a.seconds, program, reset=not just_flashed)
        (out / f"boot{b + 1}.txt").write_text(scrub(raw), encoding="utf-8", newline="")
        p = parse(raw)
        boots.append(p)
        print(f"boot {b + 1}: {len(p['samples'])} benchmarks, "
              f"{'INCOMPLETE' if not p['done'] else 'DAMAGED' if p['damage'] else 'complete'}",
              flush=True)
        for d in p["damage"]:
            print(f"  {d}", flush=True)
    (out / "samples.json").write_text(json.dumps(boots, indent=1), encoding="utf-8")
    summary = stats.summarize(boots)
    (out / "summary.json").write_text(json.dumps(summary, indent=2), encoding="utf-8")
    print(stats.table(summary))
    print(f"\nresults: {out.relative_to(ROOT)}")
    if not all(p["done"] and not p["damage"] for p in boots):
        sys.exit(1)


if __name__ == "__main__":
    main()
