#!/usr/bin/env python3
"""mg: MicroGoose driver -- stock Goose programs on microcontrollers.

    python mg.py run   examples/blink.goose              # ESP32-S3 (default target)
    python mg.py run   examples/hello.goose --target h7  # STM32H743 via ST-Link
    python mg.py build examples/sieve.goose --reserve 256K
    python mg.py flash   [--target ..]
    python mg.py monitor [--target ..] [--seconds N]

Targets:
    s3     ESP32-S3, ESP-IDF + FreeRTOS (firmware/), UART console, watchpoint guards
    esp32  classic ESP32 (WROOM-32, WROVER-E), same firmware/ project, env esp32
    h7     STM32H743 DevEBox, bare metal (ports/stm32h7/), RTT console via OpenOCD,
           MPU guards

Pipeline: the stock Goose compiler emits one C file for the program and,
separately, its runtime. This script stages the program beside lib/*.goose,
applies the two 32-bit fixes (xtensa_abi_fix, ptr64_layout), shrinks the
per-data-stack reservation to fit SRAM, and hands the C to the target's
PlatformIO project, where the port supplies the POSIX shim, the HAL and main.
"""
import argparse
import os
import re
import shutil
import socket
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent
GOOSE_VERSION = "v2026.4"
_GOOSE_HOST = {"win32": "windows-x64/goose.exe",
               "darwin": "macos-arm64/goose"}.get(sys.platform, "linux-x64/goose")
GOOSE = Path(os.environ.get("GOOSE", ROOT / f"tools/goose/goose-{GOOSE_VERSION}-{_GOOSE_HOST}"))
COMP = ROOT / "components/microgoose"
STAGE = ROOT / "build/stage"
RUNTIME = COMP / "goose_runtime.c"          # the one runtime all targets share
PIO_HOME = Path.home() / ".platformio"

TARGETS = {
    "s3": {"project": ROOT / "firmware", "env": "esp32s3", "console": "serial"},
    "esp32": {"project": ROOT / "firmware", "env": "esp32", "console": "serial"},
    "h7": {"project": ROOT / "ports/stm32h7", "env": "h743", "console": "rtt"},
}
FW = TARGETS["s3"]["project"]               # kept for older callers


def run(cmd, **kw):
    print("+", " ".join(str(c) for c in cmd), flush=True)
    r = subprocess.run([str(c) for c in cmd], **kw)
    if r.returncode:
        sys.exit(r.returncode)
    return r


def parse_size(s: str) -> int:
    m = re.fullmatch(r"(\d+)([KkMm]?)", s)
    if not m:
        sys.exit(f"bad size {s!r} (use e.g. 8K, 16K, 1M)")
    return int(m.group(1)) * {"": 1, "k": 1024, "m": 1 << 20}[m.group(2).lower()]


def stage(src: Path) -> Path:
    """Copy the program next to lib/*.goose so `import mcu;` resolves."""
    if STAGE.exists():
        shutil.rmtree(STAGE)
    STAGE.mkdir(parents=True)
    for f in (ROOT / "lib").glob("*.goose"):
        shutil.copy(f, STAGE / f.name)
    for f in src.parent.glob("*.goose"):    # sibling modules of the program
        shutil.copy(f, STAGE / f.name)
    return STAGE / src.name


# ---------------------------------------------------------------------------
# The two source fixes that make Goose's C correct on 32-bit MCUs
# ---------------------------------------------------------------------------
ABI_MARK = "/* microgoose: xtensa-abi-fix applied */\n"


def xtensa_abi_fix(c: str) -> str:
    """Work around an Xtensa GCC calling-convention bug (docs/findings.md).

    Goose declares its scalars `typedef int64_t gs_i64 __attribute__((aligned(1)))`
    so packed data can be read at any address. Xtensa GCC 15.2 picks the
    argument register pair from TYPE_ALIGN of the *argument's* type, so a
    gs_i64/gs_u64/gs_f64 value is passed in a11:a12 while every callee reads
    a12:a13. Fix: 64-bit *value* types get natural alignment; only *pointers*
    to them keep aligned(1) (gs_i64u etc.). Goose structs are all under
    #pragma pack(1), so struct layout and field access are unchanged.
    """
    if c.startswith(ABI_MARK):
        return c
    n = 0
    for t, ct in (("i64", "int64_t"), ("u64", "uint64_t"), ("f64", "double")):
        c, k = re.subn(rf"typedef {ct} gs_{t} GS_ALIGN1;",
                       f"typedef {ct} gs_{t};\ntypedef {ct} gs_{t}u GS_ALIGN1;", c)
        n += k
        c = re.sub(rf"\bgs_{t}\b(?=\s*\*)", f"gs_{t}u", c)
    if not n:
        sys.exit("xtensa_abi_fix: Goose scalar typedefs not found (compiler changed?)")
    # On Xtensa int32_t is `long`, so Goose's `ldexp(f64, i32)` clashes with
    # math.h's `ldexp(double, int)`; both are 32-bit, so math.h's can stand.
    c = re.sub(r"^gs_f64 (ldexp|frexp)\([^;]*\);\n", "", c, flags=re.M)
    return ABI_MARK + c


PTR_MARK = "/* microgoose: ptr64-layout applied */\n"


def ptr64_layout(c: str) -> str:
    """Make 32-bit C layouts match the Goose compiler's 64-bit ones.

    The Goose C backend "targets 64-bit hosts" (implementation.md §6.1): it
    computes every size, stride and offset with 8-byte pointers, so a struct
    holding a slice is 28 bytes to Goose but 24 to a 32-bit C compiler. Inside
    the packed type regions, give each pointer member (raw `T *x` or a Goose
    reference typedef `r_T x`) 8 bytes: `union { T *x; uint64_t x__mgpad; }`.
    Member access and positional initializers are unchanged.
    """
    if PTR_MARK in c[:400]:
        return c
    refs = set(re.findall(r"typedef [^;{}]*\*\s*(r_\w+) GS_ALIGN1;", c))
    ref_alt = "|".join(sorted(refs)) or "(?!x)x"
    member = re.compile(
        rf"(?<=[{{;])(\s*)((?:const\s+)?\w+\s*\*+\s*|(?:{ref_alt})\s+)(\w+);")

    def fix_body(m):
        # include the "{" so the first member matches the (?<=[{;]) anchor
        return member.sub(
            lambda k: f"{k.group(1)}union {{ {k.group(2)}{k.group(3)}; uint64_t {k.group(3)}__mgpad; }};",
            m.group(1) + m.group(2)) + m.group(3)

    def fix_region(r):
        # every struct body in the region: `struct X {...}` and `typedef struct {...} X;`
        return re.sub(r"(struct\s*\w*\s*\{)([^{}]*)(\})", fix_body, r.group(0))

    c = re.sub(r"#pragma pack\(push, 1\).*?#pragma pack\(pop\)", fix_region, c, flags=re.S)
    return PTR_MARK + c


def fix32(c: str) -> str:
    return ptr64_layout(xtensa_abi_fix(c))


# ---------------------------------------------------------------------------
# Build
# ---------------------------------------------------------------------------
def generate_program(root: Path, out: Path, reserve: int, debug: bool = False) -> str:
    """Compile a staged Goose program to C with MicroGoose's fixes; returns the
    C as the compiler wrote it (before the fixes), for reporting."""
    flags = ["--debug"] if debug else ["-O2"]
    # The compiler's floor is 64K; its elided checks assume *at most* the
    # reservation, so shrinking it afterwards is safe (runtime_impl.h notes
    # a smaller region is always safe).
    run([GOOSE, "-o", out, "--stack-reserve", "64K", *flags, root])
    c = out.read_text(encoding="utf-8")
    c, n = re.subn(r"#define GS_STACK_RESERVE \d+ull", f"#define GS_STACK_RESERVE {reserve}ull", c)
    if n != 1:
        sys.exit("could not find GS_STACK_RESERVE in the generated C")
    out.write_text(fix32(c), encoding="utf-8")
    return c


def generate_runtime(dst: Path, version: str | None = None) -> None:
    """Write the fixed runtime to dst, unless it is already there for `version`."""
    head = dst.read_text(encoding="utf-8", errors="replace")[:4000] if dst.exists() else ""
    if version and version in head and PTR_MARK in head:
        return
    dst.parent.mkdir(parents=True, exist_ok=True)
    run([GOOSE, "--emit-runtime", dst])
    dst.write_text(fix32(dst.read_text(encoding="utf-8")), encoding="utf-8")


def emit(src: Path, reserve: int, debug: bool, target: str = "s3") -> None:
    proj = TARGETS[target]["project"]
    c = generate_program(stage(src), proj / "src/app.c", reserve, debug)
    # The runtime must match the compiler that wrote the program.
    generate_runtime(RUNTIME, re.search(r"#define GS_RUNTIME_VERSION (\w+)", c).group(1))
    if proj != FW:
        # PlatformIO ports outside ESP-IDF get their own copies (it mangles
        # ../.. include paths): the runtime in src/, shared headers in include/.
        dst = proj / "src/goose_runtime.c"
        if not dst.exists() or dst.read_bytes() != RUNTIME.read_bytes():
            shutil.copy(RUNTIME, dst)
        shared = proj / "include/shared"
        shared.mkdir(parents=True, exist_ok=True)
        for f in (COMP / "compat").rglob("*.h"):
            d = shared / f.relative_to(COMP / "compat")
            d.parent.mkdir(parents=True, exist_ok=True)
            if not d.exists() or d.read_bytes() != f.read_bytes():
                shutil.copy(f, d)
    stacks = re.search(r"gs_rt_init\(argc, argv, (\d+), (\d+), (\d+)\)", c)
    if stacks:
        m, mr, wr = map(int, stacks.groups())
        print(f"[mg] {src.name}: {m} data stacks, {mr} main regions, {wr} per worker; "
              f"{reserve // 1024} KB each -> {(mr * (reserve + 64)) // 1024} KB for main")


def pio(target: str, *args, capture: bool = False):
    cmd = [sys.executable, "-m", "platformio", "run", "-d", TARGETS[target]["project"],
           "-e", TARGETS[target]["env"], *args]
    if capture:
        return subprocess.run([str(c) for c in cmd], capture_output=True, text=True,
                              encoding="utf-8", errors="replace")
    return run(cmd)


def elf(target: str) -> Path:
    return TARGETS[target]["project"] / ".pio/build" / TARGETS[target]["env"] / "firmware.elf"


# ---------------------------------------------------------------------------
# Consoles
# ---------------------------------------------------------------------------
END_MARKS = ("[microgoose] program exited", "[microgoose] program ended",
             "Rebooting...", "abort() was called")


def find_port() -> str:
    from serial.tools import list_ports
    if os.environ.get("MG_PORT"):
        return os.environ["MG_PORT"]
    # Espressif native USB, WCH CH343 (the S3 board), Silicon Labs CP210x, FTDI.
    # Not the CH340 (1A86:7523): Arduino Nano clones use it too.
    found = [p.device for p in list_ports.comports()
             if p.vid in (0x303A, 0x10C4, 0x0403) or (p.vid == 0x1A86 and p.pid == 0x55D3)]
    if len(found) == 1:
        return found[0]
    sys.exit(f"{'several' if found else 'no'} ESP32 serial ports found {found} (set MG_PORT)")


def _drain(read, seconds, until_end, echo):
    out, buf = [], ""
    deadline = time.time() + seconds
    while time.time() < deadline:
        b = read()
        if not b:
            continue
        t = b.decode("utf-8", "replace")
        out.append(t)
        if echo:
            sys.stdout.write(t)
            sys.stdout.flush()
        buf = (buf + t)[-4000:]
        if until_end and any(m in buf for m in END_MARKS):
            time.sleep(0.3)               # let the tail of a panic dump arrive
            out.append((read() or b"").decode("utf-8", "replace"))
            break
    return "".join(out)


def monitor_serial(seconds, until_end, echo, reset=True):
    import serial
    deadline = time.time() + seconds
    while time.time() < deadline:            # the port re-enumerates after a reset
        try:
            s = serial.Serial()
            s.port, s.baudrate, s.timeout = find_port(), 115200, 0.2
            s.dtr = s.rts = False          # don't hold EN/BOOT on auto-reset bridges
            s.open()
            if reset:                      # pulse EN via RTS so we see the program from boot
                s.rts = True
                time.sleep(0.1)
                s.rts = False
            with s:
                if echo:
                    print(f"[mg] monitoring {s.port} for up to {seconds:.0f}s", flush=True)
                return _drain(lambda s=s: s.read(4096), deadline - time.time(), until_end, echo)
        except (serial.SerialException, OSError):
            time.sleep(0.3)               # port vanished (re-enumerating); retry
    return ""


OPENOCD = PIO_HOME / "packages/tool-openocd"
RTT_PORT = 19021


def openocd_rtt(target, seconds, until_end, echo, program: bool):
    """One OpenOCD session: (flash,) reset, attach RTT, stream it over TCP."""
    cmds = ["init"]
    if program:
        cmds.append(f"program {{{elf(target).as_posix()}}} verify")
    cmds += ["reset run", "sleep 300",
             'rtt setup 0x20000000 64 "SEGGER RTT"', "rtt start",
             f"rtt server start {RTT_PORT} 0"]
    p = subprocess.Popen([str(OPENOCD / "bin/openocd.exe"), "-s", str(OPENOCD / "openocd/scripts"),
                          "-f", "interface/stlink.cfg", "-c", "transport select dapdirect_swd",
                          "-f", "target/stm32h7x.cfg", "-c", "; ".join(cmds)],
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    try:
        sock = None
        t0 = time.time()
        while time.time() - t0 < 60 and sock is None:
            if p.poll() is not None:
                sys.stdout.write(p.stdout.read().decode("utf-8", "replace"))
                sys.exit("openocd exited before RTT came up")
            try:
                sock = socket.create_connection(("127.0.0.1", RTT_PORT), timeout=0.5)
            except OSError:
                time.sleep(0.3)
        if sock is None:
            sys.exit("could not reach OpenOCD's RTT server")
        sock.settimeout(0.2)
        if echo:
            print(f"[mg] RTT console via ST-Link for up to {seconds:.0f}s", flush=True)

        def read():
            try:
                return sock.recv(4096)
            except TimeoutError:
                return b""
        return _drain(read, seconds, until_end, echo)
    finally:
        p.terminate()
        try:
            p.wait(5)
        except subprocess.TimeoutExpired:
            p.kill()


def flash(target):
    if TARGETS[target]["console"] == "serial":
        # Always name the port: PlatformIO's guess can land on another board.
        pio(target, "-t", "upload", "--upload-port", find_port())
    # h7 flashes inside the same OpenOCD session that reads RTT (see run_target)


def monitor(seconds: float, target: str = "s3", until_end: bool = False,
            echo: bool = True, program: bool = False) -> str:
    sys.stdout.reconfigure(errors="replace")   # Windows consoles choke on U+FFFD
    if TARGETS[target]["console"] == "serial":
        return monitor_serial(seconds, until_end, echo)
    return openocd_rtt(target, seconds, until_end, echo, program)


def main():
    ap = argparse.ArgumentParser(prog="mg", description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    for name in ("build", "run", "flash", "monitor"):
        p = sub.add_parser(name)
        p.add_argument("--target", choices=TARGETS, default=os.environ.get("MG_TARGET", "s3"))
        if name in ("build", "run"):
            p.add_argument("src", type=Path)
            p.add_argument("--reserve", default="16K", help="bytes per data stack (default 16K)")
            p.add_argument("--debug", action="store_true", help="Goose overflow/range checks on")
        if name in ("run", "monitor"):
            p.add_argument("--seconds", type=float, default=30)
    a = ap.parse_args()

    if a.cmd in ("build", "run"):
        emit(a.src.resolve(), parse_size(a.reserve), a.debug, a.target)
        pio(a.target)
    if a.cmd == "flash":
        if TARGETS[a.target]["console"] == "rtt":
            monitor(5, a.target, program=True)
        else:
            flash(a.target)
    if a.cmd == "run":
        flash(a.target)
        monitor(a.seconds, a.target, until_end=True, program=TARGETS[a.target]["console"] == "rtt")
    if a.cmd == "monitor":
        monitor(a.seconds, a.target)


if __name__ == "__main__":
    main()
