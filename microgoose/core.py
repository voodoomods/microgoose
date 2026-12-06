# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
"""MicroGoose pipeline: Goose -> C -> firmware -> board.

The stock Goose compiler emits one C file for the program and, separately,
its runtime. MicroGoose stages the program beside lib/*.goose, applies two
fixes that make that C correct on 32-bit MCUs (xtensa_abi_fix, ptr64_layout),
shrinks the per-data-stack reservation to fit SRAM, and hands the C to the
target's PlatformIO project, where the port supplies the POSIX shim, the HAL
and main.

Where things live:
  - In a git checkout, the projects are the repo's own firmware/, ports/ and
    components/ directories, and builds happen in place.
  - Installed from PyPI, those directories ship as package templates and are
    copied into a workspace under MICROGOOSE_HOME (default ~/.microgoose),
    where builds happen. PlatformIO's caches there survive upgrades.
"""
import base64
import binascii
import codecs
import hashlib
import hmac
import json
import os
import re
import secrets
import shutil
import socket
import subprocess
import sys
import sysconfig
import time
import zipfile
from pathlib import Path

from . import __version__
from .goose import GOOSE, ensure_goose  # noqa: F401  (GOOSE is re-exported for tests)

PKG = Path(__file__).resolve().parent
REPO = PKG.parent
DEV = (REPO / "firmware/platformio.ini").exists() and (REPO / "components/microgoose").is_dir()
HOME = Path(os.environ.get("MICROGOOSE_HOME", Path.home() / ".microgoose"))
TEMPLATES = REPO if DEV else PKG / "templates"
WS = REPO if DEV else HOME / "workspace"     # where projects are built

COMP = WS / "components/microgoose"
STAGE = WS / "build/stage"
RUNTIME = COMP / "goose_runtime.c"          # the one runtime all targets share
PIO_HOME = Path(os.environ.get("PLATFORMIO_CORE_DIR", Path.home() / ".platformio"))

# An eFuse field: (name, block, first bit in the block, bits, value), as
# ESP-IDF's components/efuse/<chip>/esp_efuse_table.csv places it.
# BLK_VERSION_MAJOR = 1 says BLOCK2 holds the factory's ADC calibration. QEMU's
# eFuses start at 0, and with 0 ESP-IDF calibrates the ADC by measuring it,
# which QEMU doesn't model: an S3 program that links the ADC driver (any
# `import mcu;`) stopped in a constructor before main.
S3_BLK_VERSION_MAJOR = ("BLK_VERSION_MAJOR", 2, 128, 2, 1)

# "emulator": what `--emulate` runs the same firmware in instead of a board.
TARGETS = {
    "s3": {"project": WS / "firmware", "env": "esp32s3", "console": "serial",
           "about": "ESP32-S3, ESP-IDF + FreeRTOS, UART console, watchpoint guards",
           # the N16R8: 16 MB flash, 8 MB octal PSRAM (QEMU's PSRAM is quad by default)
           "emulator": {"tool": "qemu", "machine": "esp32s3", "flash_size": 16 << 20,
                        "bootloader": 0x0,
                        "args": ["-m", "8M", "-global", "driver=ssi_psram,property=is_octal,value=true"],
                        # eFuses set the way the factory sets them (see efuse_image)
                        "efuse": {"driver": "nvram.esp32s3.efuse",
                                  "fields": [S3_BLK_VERSION_MAJOR]}}},
    "esp32": {"project": WS / "firmware", "env": "esp32", "console": "serial",
              "about": "classic ESP32 (WROOM-32, WROVER-E), ESP-IDF + FreeRTOS",
              # the WROOM-32: 4 MB flash, no PSRAM
              "emulator": {"tool": "qemu", "machine": "esp32", "flash_size": 4 << 20,
                           "bootloader": 0x1000, "args": []}},
    "h7": {"project": WS / "ports/stm32h7", "env": "h743", "console": "rtt",
           "about": "STM32H743, FreeRTOS, RTT console over ST-Link, MPU guards",
           "emulator": {"tool": "renode", "platform": "platforms/cpus/stm32h743.repl",
                        "rtt": 0x20000000}},
    "pico2w": {"project": WS / "ports/rp2350", "env": "pico2w", "console": "usb",
               "about": "Raspberry Pi Pico 2 W (RP2350), FreeRTOS, USB console: early, "
                        "no WiFi yet",
               # picoem has no USB device, so --emulate builds the pico2w_uart
               # env: the console on UART0 (ports/rp2350/platformio.ini)
               "emulator": {"tool": "picoem", "env": "pico2w_uart"}},
}

# How to find each emulator: an environment variable, else this name on PATH.
EMULATORS = {
    "renode": {"var": "MG_RENODE", "exe": "renode",
               "get": "https://renode.io (or https://github.com/renode/renode/releases)"},
    "qemu": {"var": "MG_QEMU", "exe": "qemu-system-xtensa",
             "get": "Espressif's QEMU fork, https://github.com/espressif/qemu/releases "
                    "(qemu-xtensa-softmmu)"},
    "picoem": {"var": "MG_PICOEM", "exe": "mg-picoem",
               "get": "picoem's source: `python "
                      f"{TEMPLATES / 'ports' / 'rp2350' / 'picoem' / 'build.py'} DIR` builds it "
                      "(needs git and Rust)"},
}
FW = TARGETS["s3"]["project"]

# What the workspace is made of (relative to TEMPLATES and WS).
TEMPLATE_DIRS = ("components/microgoose", "firmware", "ports/stm32h7", "ports/rp2350", "lib",
                 "examples")
# Build products inside those directories, never copied over a workspace.
_GENERATED = re.compile(r"(^|/)(\.pio|include/shared|managed_components)(/|$)"
                        r"|(^|/)sdkconfig\.(?!defaults)|(^|/)dependencies\.lock$"
                        r"|(^|/)platformio\.local\.ini$"
                        r"|(^|/)src/(app\.c|goose_runtime\.c|mg_fs_image\.c|mg_config\.c)$"
                        r"|^ports/[^/]+/src/mg_fs\.c$"
                        r"|^components/microgoose/goose_runtime\.c$")


def run(cmd, **kw):
    print("+", " ".join(str(c) for c in cmd), flush=True)
    r = subprocess.run([str(c) for c in cmd], **kw)
    if r.returncode:
        sys.exit(r.returncode)
    return r


# A worker's native stack: what both ports give it (sdkconfig.defaults'
# CONFIG_PTHREAD_TASK_STACK_SIZE_DEFAULT, mg_h7.c's WORKER_STACK), and the
# least --worker-stack takes.
WORKER_STACK = 16 * 1024
WORKER_STACK_MIN = 2 * 1024


def parse_size(s: str) -> int:
    m = re.fullmatch(r"(\d+)([KkMm]?)", s)
    if not m:
        sys.exit(f"bad size {s!r} (use e.g. 8K, 16K, 1M)")
    return int(m.group(1)) * {"": 1, "k": 1024, "m": 1 << 20}[m.group(2).lower()]


def sync_workspace() -> None:
    """Bring the build workspace up to date with this version's templates.

    Only files that differ are written, so PlatformIO's incremental builds and
    caches survive. A no-op in a git checkout, where the workspace is the repo.
    """
    if WS == TEMPLATES:
        return
    stamp = WS / ".microgoose-version"
    if stamp.exists() and stamp.read_text().strip() == __version__:
        return
    for d in TEMPLATE_DIRS:
        for f in (TEMPLATES / d).rglob("*"):
            rel = f.relative_to(TEMPLATES).as_posix()
            if not f.is_file() or _GENERATED.search(rel) or "__pycache__" in rel:
                continue
            dst = WS / rel
            if not dst.exists() or dst.read_bytes() != f.read_bytes():
                dst.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(f, dst)
    stamp.write_text(__version__ + "\n")


def stage(src: Path) -> Path:
    """Copy the program next to lib/*.goose so `import mcu;` resolves."""
    if STAGE.exists():
        shutil.rmtree(STAGE)
    STAGE.mkdir(parents=True)
    for f in (WS / "lib").glob("*.goose"):
        shutil.copy(f, STAGE / f.name)
    for f in src.parent.glob("*.goose"):    # sibling modules of the program
        shutil.copy(f, STAGE / f.name)
    if uses_old_esp(src):
        print(f"microgoose: {src.name}: `import esp;` is now `import mcu;`; "
              "the old name still works", file=sys.stderr)
    return STAGE / src.name


def uses_old_esp(src: Path) -> bool:
    """Whether the program imports `esp`, the 0.1 name of `mcu`, rather than
    an esp.goose of its own."""
    if (src.parent / "esp.goose").is_file():
        return False
    text = src.read_text(encoding="utf-8", errors="replace")
    return re.search(r"^\s*import\s+esp\s*;", text, re.M) is not None


# ---------------------------------------------------------------------------
# The two source fixes that make Goose's C correct on 32-bit MCUs
# ---------------------------------------------------------------------------
ABI_MARK = "/* microgoose: xtensa-abi-fix applied */\n"


# C library functions (from headers the generated C includes) that take or
# return an `int`, which a Goose prototype spells int32_t.
LIBC_INT_FNS = ("ldexp", "frexp", "abs", "atoi", "rand", "srand", "putchar", "getchar")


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
    # On Xtensa and Arm int32_t is `long`, so a Goose prototype for a C
    # library function with an `int` in it, such as `ldexp(f64, i32)` or an
    # `extern fn` bound to "abs", clashes with the C header's. int and long
    # are both 32-bit there, so the header's declaration can stand.
    c = re.sub(rf"^gs_\w+ ({'|'.join(LIBC_INT_FNS)})\([^;]*\);\n", "", c, flags=re.M)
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


IO_MARK = "/* microgoose: small-stack-io applied */\n"


def small_stack_io(c: str) -> str:
    """Shrink the runtime's on-stack I/O buffers to fit an MCU task's stack.

    read_file and the stdin readers copy through a 64 KB stack buffer, and
    every path call keeps a 4 KB path buffer; the Goose task on ESP-IDF has
    24 KB of native stack. The buffers are only staging (each is used in a
    loop), so a smaller one changes nothing but the number of reads. Paths
    longer than the board's file tree allows (mg_fs.h: MG_FS_PATH) are
    refused, the way the runtime refuses any path that does not fit.
    """
    if IO_MARK in c[:400]:
        return c
    c, n = re.subn(r"uint8_t buf\[65536\];", "uint8_t buf[1024];", c)
    c, k = re.subn(r"#define GS_OS_PATH_MAX 4096\b", "#define GS_OS_PATH_MAX 256", c)
    if n < 1 or k != 1:
        sys.exit("small_stack_io: the runtime's I/O buffers were not where expected")
    return IO_MARK + c


SYNC_MARK = "/* microgoose: own-sync applied */\n"
SYNC_AT = "#include <pthread.h>\n\ntypedef pthread_mutex_t gs_mutex;"


def own_sync(c: str) -> str:
    """Point the runtime's mutexes and condition variables at MicroGoose's.

    The runtime locks a mutex twice and signals a condition variable once
    for each queue message. ESP-IDF's pthread mutex is a FreeRTOS mutex, and
    its signal takes a lock even when nobody waits; mg_sync.c makes the
    uncontended cases one atomic operation each. The include goes right
    after the runtime's <pthread.h>, so only the runtime's own calls change,
    and only in a board's build (mg_prefix.h defines MICROGOOSE): the 32-bit
    host build (tests/host32.py) keeps the PC's pthreads.
    """
    if SYNC_MARK in c[:400]:
        return c
    if c.count(SYNC_AT) != 1:
        sys.exit("own_sync: the runtime's pthread mutexes were not where expected")
    c = c.replace(SYNC_AT, SYNC_AT.replace(
        "\n\n", '\n#ifdef MICROGOOSE\n#include "mg_sync.h"     /* mg_sync.c */\n#endif\n\n'))
    return SYNC_MARK + c


QNODE_MARK = "/* microgoose: own-qnode applied */\n"
QNODE_AT = "GS_API void gs_qfree(gs_queue *q);\n"
QNODE_INCLUDE = ("#if defined(MICROGOOSE) && GS_NEED_THREADS\n"
                 '#include "mg_qnode.h"    /* mg_qnode.c */\n'
                 "#else\n"
                 "#define mg_qnode_alloc malloc\n"
                 "#endif\n")
QNODE_ALLOC = "(gs_qnode *)malloc(sizeof(gs_qnode) + (size_t)size)"


def own_qnode(c: str, runtime: bool) -> str:
    """Take queue nodes from MicroGoose's cache (mg_qnode.c).

    qput mallocs a node for each message and the receiver frees it; on the
    ESP32s that malloc and free cost several microseconds. The include goes
    right after the runtime's queue declarations, in the runtime and in the
    generated program alike (`runtime` says which this is), and makes every
    free after it in that file mg_qnode_free, which knows the cache's nodes
    by address and passes anything else to the C library. In the runtime,
    qput's malloc becomes mg_qnode_alloc. Only a board's build with threads
    sees the include: the host build keeps malloc and free.
    """
    if QNODE_MARK in c[:400]:
        return c
    if c.count(QNODE_AT) != 1:
        sys.exit("own_qnode: the runtime's queue declarations were not where expected")
    c = c.replace(QNODE_AT, QNODE_AT + QNODE_INCLUDE)
    if runtime:
        if c.count(QNODE_ALLOC) != 1:
            sys.exit("own_qnode: qput's malloc was not where expected")
        c = c.replace(QNODE_ALLOC, QNODE_ALLOC.replace("malloc(", "mg_qnode_alloc("))
    return QNODE_MARK + c


GLOBALS_MARK = "/* microgoose: own-globals applied */\n"
GLOBALS_CALL = "gs_aligned_calloc(sizeof(gs_globals_t))"
GLOBALS_ALLOC = f"    gs_gl = {GLOBALS_CALL};\n"
GLOBALS_DECL = "static GS_TLS void *gs_gl;\n"
GLOBALS_FREE = "    gs_aligned_free(gs_gl);\n    gs_gl = NULL;\n"
GLOBALS_GL = "#define GS_GL ((gs_globals_t *)gs_gl)\n"
GLOBALS_CODE = "/* ---- code ---- */\n"
GLOBALS_ENTRY = re.compile(r"^static void (gs_tmain_\w+)\(uint8_t \*p\) \{\n", re.M)
GLOBALS_FIELD = re.compile(r"\bGS_GL->(\w+)")
GLOBALS_BLOCK = ("#ifdef MICROGOOSE\n"
                 "static GS_TLS void *mg_gl_block;    /* what a worker's entry allocated of its "
                 "globals */\n"
                 "#endif\n")
GLOBALS_PART = """\
#ifdef MICROGOOSE
/* A worker's copy of the globals holds only the part its program uses
   (own_globals in microgoose's core.py): bytes [lo, hi) of gs_globals_t.
   gs_gl is where the whole struct would start, so GS_GL->field reaches the
   fields in that part. MG_GL_NONE is for a worker that uses no global:
   nothing is allocated, and the address is one no board maps. */
#define MG_GL_LO(f) offsetof(gs_globals_t, f)
#define MG_GL_HI(f) (offsetof(gs_globals_t, f) + sizeof(((gs_globals_t *)0)->f))
#define MG_GL_ADD(lo, hi, f) do { \\
        if (MG_GL_LO(f) < lo) lo = MG_GL_LO(f); \\
        if (MG_GL_HI(f) > hi) hi = MG_GL_HI(f); \\
    } while (0)
#define MG_GL_NONE ((void *)(uintptr_t)0xF0000000u)
static void mg_gl_part(size_t lo, size_t hi) {
    lo &= ~(size_t)7;       /* the fields keep the alignment a whole copy gives them */
    mg_gl_block = mg_globals_alloc(hi - lo);
    if (!mg_gl_block) gs_panic("out of memory copying globals");
    gs_gl = (void *)((uintptr_t)mg_gl_block - lo);
}
#endif
"""


def _c_code(text: str) -> str:
    """C with its string and character literals and comments blanked, so a
    name or a brace found in it is code."""
    return re.sub(r'"(?:[^"\\\n]|\\.)*"|\'(?:[^\'\\\n]|\\.)*\'|/\*.*?\*/|//[^\n]*',
                  lambda m: re.sub(r"[^\n]", " ", m.group(0)), text, flags=re.S)


def worker_globals(c: str) -> tuple[dict[str, list[str] | None], str]:
    """Which globals each worker's entry needs in its copy, from the
    generated C: {entry: fields, or None for the whole struct}, and why the
    whole program keeps whole copies ("" if it doesn't).

    The compiler copies into a worker's instance the globals its program
    uses (goose_spec.md 11.2), and its entry names them. That set is taken
    only where the C agrees: every function the entry can reach, by any
    mention of its name, touches the globals only as GS_GL->field, and only
    fields the entry names. A function named outside any function (a table
    of them, say) counts as reachable from every entry. Anything else, or
    code in a shape not expected, keeps the whole copy."""
    entries = [m.group(1) for m in GLOBALS_ENTRY.finditer(c)]
    whole: dict[str, list[str] | None] = {e: None for e in entries}
    at = c.find(GLOBALS_CODE)
    if at < 0:
        return whole, "the generated code section was not found"
    head, code = _c_code(c[:at]), _c_code(c[at:])
    bodies: dict[str, str] = {}
    name, lines = None, []
    for line in code.split("\n")[1:]:
        if name is None:
            if not line.strip() or line.startswith("#"):
                continue
            m = re.match(r"[A-Za-z_][^;{}=]*?\b(\w+)\([^;{}]*\) \{$", line)
            if not m:
                return whole, f"a line between functions was not expected: {line[:60]!r}"
            name, lines = m.group(1), []
        elif line == "}":
            if name in bodies:
                return whole, f"{name} is defined twice"
            bodies[name] = "\n".join(lines)
            name = None
        else:
            lines.append(line)
    if name is not None or any(e not in bodies for e in entries):
        return whole, "a worker's entry was not found whole"
    # The globals pointer itself: each entry sets and checks it, the program's
    # start sets it once, and nothing else may name it.
    if len(re.findall(r"\bgs_gl\b", code)) != 2 * len(entries) + 1:
        return whole, "gs_gl is used where not expected"
    # Before the code only the declaration, the release and GS_GL name it.
    if len(re.findall(r"\bgs_gl\b", head)) != 4 or len(re.findall(r"\bGS_GL\b", head)) != 1:
        return whole, "gs_gl is used where not expected"
    idents = {n: set(re.findall(r"[A-Za-z_]\w*", b)) for n, b in bodies.items()}
    # Functions named outside any function, other than once as a prototype.
    bare: set[str] = set()
    protos: dict[str, int] = {}
    for m in re.finditer(r"([A-Za-z_]\w*)(\s*\()?", head):
        if m.group(1) in bodies:
            if m.group(2):
                protos[m.group(1)] = protos.get(m.group(1), 0) + 1
            else:
                bare.add(m.group(1))
    loose = bare | {n for n, k in protos.items() if k > 1}
    out: dict[str, list[str] | None] = {}
    for e in entries:
        named = set(GLOBALS_FIELD.findall(bodies[e]))
        seen, todo = set(), [n for n in idents[e] | loose if n in bodies and n != e]
        ok = True
        while todo and ok:
            n = todo.pop()
            if n in seen or n in whole:     # another entry runs on its own thread
                continue
            seen.add(n)
            b = bodies[n]
            if "gs_globals_main" in idents[n] and n != "gs_program_init":
                ok = False
            if len(re.findall(r"\bGS_GL\b", b)) != len(GLOBALS_FIELD.findall(b)):
                ok = False
            if not set(GLOBALS_FIELD.findall(b)) <= named:
                ok = False
            todo += [x for x in idents[n] if x in bodies and x not in seen]
        if len(re.findall(r"\bGS_GL\b", bodies[e])) != len(GLOBALS_FIELD.findall(bodies[e])):
            ok = False
        out[e] = sorted(named) if ok else None
    return out, ""


def own_globals(c: str) -> str:
    """Give each worker a copy of only the globals it uses, from the port.

    A worker's thread entry allocates a zeroed copy of every global in the
    program at each spawn, and fills in the ones its program uses. The suite's 37 KB
    of globals were zeroed for every worker, and none of its workers uses
    one: a third of the WROOM's free RAM for two of them
    (docs/benchmarks/optimizations.md, sections 4 and 9). In a board's
    build the entry now takes the bytes from its first used global to its
    last (worker_globals says which), through mg_globals_alloc
    (mg_compat.c, mg_h7.c), which chooses where a zeroed block comes from;
    a worker that uses none allocates nothing. The host build keeps the
    compiler's allocation (gs_aligned_calloc, whole 128-byte lines).
    """
    if GLOBALS_MARK in c[:400]:
        return c
    n = c.count(GLOBALS_ALLOC)
    if n != len(GLOBALS_ENTRY.findall(c)) or c.count(GLOBALS_CALL) != n:
        sys.exit("own_globals: a worker's globals were allocated where not expected")
    if not n:
        return GLOBALS_MARK + c
    for what in (GLOBALS_DECL, GLOBALS_FREE, GLOBALS_GL):
        if c.count(what) != 1:
            sys.exit("own_globals: the globals pointer was not where expected")
    fields, why = worker_globals(c)
    if why:
        print(f"[mg] each worker gets a whole copy of the globals: {why}", flush=True)

    def entry(m: re.Match) -> str:
        used = fields[m.group(1)]
        if used is None:
            part = "mg_gl_part(0, sizeof(gs_globals_t));"
        elif not used:
            part = "gs_gl = MG_GL_NONE;     /* this worker uses no global */"
        else:
            more = "".join(f"        MG_GL_ADD(lo, hi, {f});\n" for f in used[1:])
            part = (f"{{\n        size_t lo = MG_GL_LO({used[0]}), hi = MG_GL_HI({used[0]});\n"
                    f"{more}        mg_gl_part(lo, hi);\n    }}")
        return (f"#ifdef MICROGOOSE\n    {part}\n#else\n{GLOBALS_ALLOC}#endif\n")

    out, at = [], 0
    for m in GLOBALS_ENTRY.finditer(c):
        end = c.index("\n}\n", m.end())
        body = c[m.end():end]
        if body.count(GLOBALS_ALLOC) != 1:
            sys.exit("own_globals: a worker's globals were allocated where not expected")
        out += [c[at:m.end()], body.replace(GLOBALS_ALLOC, entry(m))]
        at = end
    c = "".join(out) + c[at:]
    c = c.replace(GLOBALS_DECL, GLOBALS_DECL + GLOBALS_BLOCK)
    c = c.replace(GLOBALS_FREE, "#ifdef MICROGOOSE\n    free(mg_gl_block);\n"
                  "    mg_gl_block = NULL;\n#else\n    gs_aligned_free(gs_gl);\n#endif\n"
                  "    gs_gl = NULL;\n")
    c = c.replace(GLOBALS_GL, GLOBALS_GL + GLOBALS_PART)
    return GLOBALS_MARK + c


WORKER_MARK = "/* microgoose: worker-reserve applied */\n"
WORKER_AT = "GS_API uint8_t *gs_reserve_region(gs_stack *stack) {\n"
WORKER_DECL = ("#ifdef MICROGOOSE\n"
               "/* What each data stack of a worker reserves, or 0 for the main program's\n"
               "   size: the program's C defines it (microgoose --worker-reserve). */\n"
               "extern const unsigned long long mg_worker_reserve;\n"
               "#endif\n")
WORKER_SIZE_AT = "    size_t usable = gs_region_usable;\n    uint8_t *p;\n    for (;;) {\n"
WORKER_SIZE = ("    size_t usable = gs_region_usable;\n"
               "#ifdef MICROGOOSE\n"
               "    /* A worker's data stacks, in whole pages like the main program's. */\n"
               "    if (gs_current_thread_id >= 0 && mg_worker_reserve) {\n"
               "        usable = (size_t)mg_worker_reserve;\n"
               "        usable -= usable % gs_region_page;\n"
               "        if (!usable) usable = gs_region_page;\n"
               "    }\n"
               "#endif\n"
               "    uint8_t *p;\n    for (;;) {\n")


def worker_stacks(c: str) -> str:
    """Let a worker's data stacks have a size of their own.

    The runtime reserves every data stack at one size (GS_STACK_RESERVE),
    and a board commits all of it: there is no MMU to commit only what is
    touched. A program whose main stacks need 16 KB then pays 16 KB for
    every stack of every worker too, whatever a worker uses. Every worker
    of the benchmark suite used 0 bytes of its 16 KB
    (docs/benchmarks/optimizations.md, section 9). Where a program is built
    with --worker-reserve, a region reserved on a worker's thread takes
    that size. A smaller region is always safe for the checks the compiler
    leaves out (gs_reserve_region's own note), and the guard behind it
    catches a stack that outgrows it sooner. Only a board's build sees it.
    """
    if WORKER_MARK in c[:600]:
        return c
    if c.count(WORKER_AT) != 1 or c.count(WORKER_SIZE_AT) != 1:
        sys.exit("worker_stacks: the runtime's region reservation was not where expected")
    c = c.replace(WORKER_AT, WORKER_DECL + WORKER_AT).replace(WORKER_SIZE_AT, WORKER_SIZE)
    return WORKER_MARK + c


NATIVE_MARK = "/* microgoose: worker-stack applied */\n"
NATIVE_AT = "            if (!failed) failed = pthread_create(&handle, &attr, gs_thread_main, t);\n"
NATIVE_SIZE = ("#ifdef MICROGOOSE\n"
               "            if (!failed) {\n"
               "                /* A worker's native stack, or 0 for the board's own size: the\n"
               "                   program's C defines it (microgoose --worker-stack). */\n"
               "                extern const unsigned long long mg_worker_stack;\n"
               "                if (mg_worker_stack)\n"
               "                    failed = pthread_attr_setstacksize(&attr, (size_t)mg_worker_stack);\n"
               "            }\n"
               "#endif\n")


def worker_native_stack(c: str) -> str:
    """Let a worker's native stack have a size the program's build names.

    The runtime starts every worker with pthread's default attributes, and a
    board gives that 16 KB: what a deep call chain in any worker has to fit.
    The benchmark suite's workers used 1.8 KB of it at most
    (docs/benchmarks/optimizations.md, section 9). Where a program is built
    with --worker-stack, each worker is started with that size instead. Both
    ports' pthread_create take the attribute; neither checks the size beyond
    its own minimum, so emit() does. Only a board's build sees it.
    """
    if NATIVE_MARK in c[:800]:
        return c
    if c.count(NATIVE_AT) != 1:
        sys.exit("worker_native_stack: the runtime's thread start was not where expected")
    return NATIVE_MARK + c.replace(NATIVE_AT, NATIVE_SIZE + NATIVE_AT)


POOL_MARK = "/* microgoose: worker-pool applied */\n"
POOL_CALL = ("#if defined(MICROGOOSE) && defined(ESP_PLATFORM)\n"
             "            /* A parked worker's thread, or a new one (mg_compat.c). */\n"
             "            extern int mg_worker_create(pthread_t *, const pthread_attr_t *,\n"
             "                                        void *(*)(void *), void *);\n"
             "            if (!failed) failed = mg_worker_create(&handle, &attr, gs_thread_main, t);\n"
             "#else\n"
             + NATIVE_AT +
             "#endif\n")
# What the runtime keeps per thread (GS_TLS). Each is set as a worker
# starts or given back as it ends, so a parked thread runs the next worker
# as a new thread would: checked in the runtime of Goose v2026.5
# (docs/benchmarks/optimizations.md, section 15). A name that isn't here
# stops the build until someone checks it. A program's own thread-locals,
# which the compiler makes for each program, are set back at each worker's
# entry instead (fresh_thread_locals).
POOL_TLS_RUNTIME = {"gs_stks", "gs_nstks", "gs_gl", "gs_contain", "gs_current_thread_id",
                    "gs_regions", "gs_nregions", "gs_regions_cap", "gs_native_lo",
                    "gs_native_hi", "gs_sigstack"}
POOL_TLS_DECL = re.compile(r"^[ \t]*(?:static[ \t]+)?GS_TLS\b([^;]*);", re.M)
POOL_IF = "#if defined(MICROGOOSE) && defined(ESP_PLATFORM)\n"


def thread_locals(c: str) -> dict[str, str | None]:
    """The names c declares GS_TLS (`#define GS_TLS` isn't one), each with
    its initializer, or None for none."""
    found: dict[str, str | None] = {}
    for m in POOL_TLS_DECL.finditer(c):
        decl = m.group(1)
        if any(ch in decl for ch in "{}()"):
            sys.exit(f"worker_pool: a thread-local in a form it doesn't know: GS_TLS{decl};")
        for part in decl.split(","):
            name, eq, init = part.partition("=")
            ident = re.findall(r"[A-Za-z_]\w*", name)
            if ident:
                found[ident[-1]] = init.strip() if eq else None
    return found


def check_thread_locals(c: str, known: set[str], what: str) -> None:
    """Stop the build if c keeps per thread what worker_pool hasn't checked."""
    new = sorted(set(thread_locals(c)) - known)
    if new:
        sys.exit(f"worker_pool: the {what} keeps {', '.join(new)} per thread, and a parked "
                 "thread would carry it from one worker to the next. Check that each is set "
                 "as a worker starts or cleared as it ends, then add it to core.py's "
                 "POOL_TLS_RUNTIME.")


def worker_pool(c: str) -> str:
    """Start a worker on a parked thread where there is one (the ESP32s;
    only a board with PSRAM parks).

    The runtime creates a pthread for every worker, and the thread ends with
    it: on the ESP32s, creating it was the largest part of what a spawn cost
    (docs/benchmarks/optimizations.md, section 15). mg_compat.c's
    mg_worker_create keeps a few finished workers' threads parked and hands
    one the next worker, or creates a thread as before. A parked thread
    keeps its thread-locals, so the build stops if the runtime has one that
    isn't known to be set at a worker's start (check_thread_locals).
    """
    if POOL_MARK in c[:800]:
        return c
    if c.count(NATIVE_AT) != 1:
        sys.exit("worker_pool: the runtime's thread start was not where expected")
    check_thread_locals(c, POOL_TLS_RUNTIME, "runtime")
    return POOL_MARK + c.replace(NATIVE_AT, POOL_CALL)


FRESH_MARK = "/* microgoose: fresh-thread-locals applied */\n"


def fresh_thread_locals(c: str) -> str:
    """Start each worker with the program's thread-locals as a new thread has them.

    The compiler keeps some of a program's state per thread: the stacks and
    globals a worker's entry sets up, and what a `return ... from` carries
    as it unwinds (gs_rf says one is under way). A new thread has each at
    its initial value. A parked thread (worker_pool) has the last worker's,
    and an abort in the middle of a `return ... from` could leave one set.
    So on the ESP32s each worker's entry sets them back first.
    """
    if FRESH_MARK in c[:600]:
        return c
    tls = thread_locals(c)
    if tls:
        reset = "".join(f"    {n} = {i};\n" if i is not None
                        else f"    memset((void *)&{n}, 0, sizeof({n}));\n"
                        for n, i in sorted(tls.items()))
        block = (POOL_IF + "    /* As a new thread has them: a parked one may run this worker. */\n"
                 + reset + "#endif\n")
        c = GLOBALS_ENTRY.sub(lambda m: m.group(0) + block, c)
    return FRESH_MARK + c


SUMS_MARK = "/* microgoose: plain-sums applied */\n"
SUMS_BLOCK = re.compile(
    r"^( *)/\* loop shape: sum terms in blocks of (\d+) \*/\n\1while \((.+)\) \{$", re.M)


def plain_sums(c: str) -> str:
    """Run Goose's in-order sums one term at a time.

    The compiler restates a float sum such as `for k in n { s += a[k] * b[k]; }`
    as two copies of the loop (implementation.md §6.12): `while (8 or more
    left) { 8 terms into a local array; add them to s in order }`, then the
    rest one at a time. On a desktop the term loop vectorizes. The MCUs have
    no vector float unit, so the array only adds a store and a load per term,
    and on the ESP32s the block's 64-bit counters cost two compares a term,
    where GCC counts the plain loop in 32 bits: the suite's matmul_f32 took
    1.6 (H7) to 2.5 (WROOM) times as long as it does one term at a time
    (docs/benchmarks/optimizations.md, section 6). Both copies run the same
    body in the same order, so turning the first off leaves the second to
    run every term, with the same values, the same rounding and the same
    checks.

    Since Goose v2026.5 the compiler leaves the one-at-a-time copy out when it
    knows the count is a whole number of blocks (`for k in 64`): the blocked
    loop is then the whole sum, and turning it off would skip every term.
    Such a loop is rewritten as the one-at-a-time copy v2026.4 wrote after
    it (sums_one_at_a_time): the same terms, added in the same order. A
    blocks-only loop of any other shape is left as the compiler wrote it,
    which is right, only slower.
    """
    if SUMS_MARK in c[:400]:
        return c
    c = SUMS_ALONE.sub(sums_one_at_a_time, c)

    def one(m: re.Match) -> str:
        indent = m.group(1)
        close = c.find(f"\n{indent}}}\n", m.end())
        rest = c[close + len(indent) + 3:] if close >= 0 else ""
        if not rest.startswith(f"{indent}for (; "):
            return m.group(0)               # no one-at-a-time copy follows: this loop is the sum
        return (f"{indent}/* loop shape: sum terms in blocks of {m.group(2)}, "
                f"run one at a time by microgoose */\n{indent}while (0 && ({m.group(3)})) {{")

    return SUMS_MARK + SUMS_BLOCK.sub(one, c)


# A sum the compiler wrote as blocks alone (Goose v2026.5, a count known to be
# a whole number of blocks):
#
#     /* loop shape: sum terms in blocks of 8 */
#     while (N - k >= 8) {
#         gs_f32 t10[8];
#         for (int64_t t9 = 0; t9 < 8; t9++, k++) {
#             ...the term's own lines...
#             t10[t9] = TERM;
#         }
#         for (int64_t t13 = 0; t13 < 8; t13++) s = s + t10[t13];
#     }
SUMS_ALONE = re.compile(
    r"^(?P<i> *)/\* loop shape: sum terms in blocks of (?P<b>\d+) \*/\n"
    r"(?P=i)while \((?P<n>[^\n]+) - (?P<k>\w+) >= (?P=b)\) \{\n"
    r"(?P=i)    (?P<ty>\w+) (?P<arr>\w+)\[(?P=b)\];\n"
    r"(?P=i)    for \(int64_t (?P<t>\w+) = 0; (?P=t) < (?P=b); (?P=t)\+\+, (?P=k)\+\+\) \{\n"
    r"(?P<body>(?:(?P=i)        [^\n]*\n)*?)"
    r"(?P=i)        (?P=arr)\[(?P=t)\] = (?P<term>[^\n]+);\n"
    r"(?P=i)    \}\n"
    r"(?P=i)    for \(int64_t (?P<u>\w+) = 0; (?P=u) < (?P=b); (?P=u)\+\+\) "
    r"(?P<s>\w+) = (?P=s) \+ (?P=arr)\[(?P=u)\];\n"
    r"(?P=i)\}\n"
    r"(?!(?P=i)for \(; )", re.M)              # a copy after it: plain_sums turns this one off


def sums_one_at_a_time(m: re.Match) -> str:
    """One blocks-only sum (SUMS_ALONE) as the loop v2026.4 wrote for the terms
    left after the blocks: `for (; k < N; k++) { ...; s = (s + (T)(TERM)); }`.
    Each term is worked out and added in the order the blocks took them, so
    the sum, its rounding and its checks are the same. The cast to the
    block's element type T does what storing the term in the block did (the
    suite's mat_check adds f32 values to an f64 sum through an f64 block).
    The block's counter and array may appear nowhere else in the loop, or
    the loop is left."""
    i, k, n = m["i"], m["k"], m["n"]
    body, term = m["body"], m["term"]
    words = set(re.findall(r"\w+", body + term + n))
    if {m["t"], m["arr"], m["u"]} & words or m["s"] in set(re.findall(r"\w+", body + term)):
        return m.group(0)
    inner = "".join(line[4:] + "\n" for line in body.splitlines())
    return (f"{i}/* loop shape: sum terms in blocks of {m['b']}, run one at a time by microgoose */\n"
            f"{i}for (; {k} < {n}; {k}++) {{\n"
            f"{inner}"
            f"{i}    {m['s']} = ({m['s']} + ({m['ty']})({term}));\n"
            f"{i}}}\n")


# ---------------------------------------------------------------------------
# Build
# ---------------------------------------------------------------------------
def shown_path(p: Path) -> str:
    """How to name one of the user's files in a message: as they would have
    typed it, relative to the current folder, when it is inside that folder."""
    try:
        rel = Path(os.path.relpath(p))
    except ValueError:                     # on another drive
        return str(p)
    return str(p) if rel.parts[:1] == ("..",) else rel.as_posix()


def c_string_escape(s: str) -> str:
    """s as it goes between the quotes of a C string literal."""
    return s.replace("\\", "\\\\").replace('"', '\\"')


# The C's comments, character literals and string literals, in one pass so a
# quote inside one of them doesn't start a string.
C_TOKENS = re.compile(r"//[^\n]*|/\*.*?\*/|'(?:[^'\\\n]|\\.)*'|\"(?:[^\"\\\n]|\\.)*\"", re.S)


def name_users_files(c: str, shown_as: dict[str, str]) -> str:
    """Give the generated C the user's file names in place of the staged
    copies': escaped inside string literals (gs_file0[] = "...", which runtime
    errors print), as typed in comments. A Windows path outside the current
    folder has backslashes, which a literal can't take as they are."""
    if not shown_as:
        return c

    def rename(m: re.Match) -> str:
        tok = m.group(0)
        if tok.startswith('"'):
            for staged, shown in shown_as.items():
                tok = tok.replace(c_string_escape(staged), c_string_escape(shown))
        elif tok.startswith("/"):
            for staged, shown in shown_as.items():
                tok = tok.replace(staged, shown)
        return tok
    return C_TOKENS.sub(rename, c)


def generate_program(root: Path, out: Path, reserve: int, debug: bool = False,
                     includes: tuple[str, ...] = (), worker_reserve: int = 0,
                     shown_as: dict[str, str] | None = None, worker_stack: int = 0,
                     stack_report: bool = False) -> str:
    """Compile a staged Goose program to C with MicroGoose's fixes; returns the
    C as the compiler wrote it (before the fixes), for reporting. `includes`
    are C headers (beside the program) that the generated C #includes, for
    the C functions its `extern fn`s bind. `worker_reserve` is what each data
    stack of a worker reserves, 0 for `reserve` (worker_stacks), and
    `worker_stack` a worker's native stack, 0 for the board's size
    (worker_native_stack). `stack_report`: the port measures each data
    stack's use (mg_stack_report). `shown_as`
    maps staged files' paths to the names the compiler's errors and warnings
    should give them: the user's own files, not the copies in build/stage."""
    flags = ["--debug"] if debug else ["-O2"]
    for h in includes:
        flags += ["--include", h]
    # The compiler's floor is 64K; its elided checks assume *at most* the
    # reservation, so shrinking it afterwards is safe (runtime_impl.h notes
    # a smaller region is always safe).
    out.parent.mkdir(parents=True, exist_ok=True)
    cmd = [str(c) for c in (ensure_goose(), "-o", out, "--stack-reserve", "64K", *flags, root)]
    print("+", " ".join(cmd), flush=True)
    r = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
    for said, stream in ((r.stdout, sys.stdout), (r.stderr, sys.stderr)):
        for staged, shown in (shown_as or {}).items():
            said = said.replace(staged, shown)
        stream.write(said)
        stream.flush()
    if r.returncode:
        sys.exit(r.returncode)
    c = out.read_text(encoding="utf-8")
    c = name_users_files(c, shown_as or {})   # where runtime errors say they happened
    c, n = re.subn(r"#define GS_STACK_RESERVE \d+ull", f"#define GS_STACK_RESERVE {reserve}ull", c)
    if n != 1:
        sys.exit("could not find GS_STACK_RESERVE in the generated C")
    text = fix32(fresh_thread_locals(plain_sums(own_globals(own_qnode(c, runtime=False)))))
    define = f"#define GS_STACK_RESERVE {reserve}ull\n"
    text = text.replace(define, define + "#ifdef MICROGOOSE\n"
                        f"const unsigned long long mg_worker_reserve = {worker_reserve}ull;"
                        "   /* --worker-reserve; 0: as above */\n"
                        f"const unsigned long long mg_worker_stack = {worker_stack}ull;"
                        "   /* --worker-stack; 0: the board's size */\n"
                        f"const unsigned char mg_stack_report_on = {int(stack_report)};"
                        "   /* --stack-report */\n#endif\n", 1)
    out.write_text(text, encoding="utf-8")
    return c


def generate_runtime(dst: Path, version: str | None = None) -> None:
    """Write the fixed runtime to dst, unless it is already there for `version`."""
    head = dst.read_text(encoding="utf-8", errors="replace")[:4000] if dst.exists() else ""
    if version and version in head and all(m in head for m in (PTR_MARK, IO_MARK, SYNC_MARK,
                                                                QNODE_MARK, WORKER_MARK,
                                                                NATIVE_MARK, POOL_MARK)):
        return
    dst.parent.mkdir(parents=True, exist_ok=True)
    run([ensure_goose(), "--emit-runtime", dst])
    c = dst.read_text(encoding="utf-8")
    dst.write_text(worker_pool(worker_native_stack(worker_stacks(
        own_qnode(own_sync(small_stack_io(fix32(c))), runtime=True)))), encoding="utf-8")


FLASH_DIR = "flash"       # the folder of the board's tree that survives a reset (mg_fs.h)


def collect_data(base: Path, paths) -> dict[str, bytes]:
    """The files for the board's file tree: each --data path (a file or a
    whole folder), named by its path relative to the program's folder
    (`base`), or from the folder given when it is outside that."""
    files: dict[str, bytes] = {}
    for p in map(Path, paths or ()):
        p = p if p.is_absolute() else Path.cwd() / p
        if not p.exists():
            sys.exit(f"--data {p}: no such file or folder")
        for f in sorted(p.rglob("*")) if p.is_dir() else [p]:
            if not f.is_file():
                continue
            try:
                name = f.resolve().relative_to(base.resolve()).as_posix()
            except ValueError:
                name = f.relative_to(p.parent).as_posix()
            if len(name.encode()) + 5 > 255:
                sys.exit(f"--data {f}: the path {name!r} is too long for the board")
            if name == FLASH_DIR or name.startswith(FLASH_DIR + "/"):
                sys.exit(f"--data {f}: {FLASH_DIR}/ is the board's own storage, kept across "
                         "resets; an image can't bring files into it. Copy them in with "
                         f"`{command()} sftp`, or name the folder something else.")
            files[name] = f.read_bytes()
    return files


def _c_bytes(name: str, data: bytes) -> str:
    rows = (",".join(str(b) for b in data[i:i + 32]) for i in range(0, len(data), 32))
    body = ",\n".join(rows)
    return f"static const uint8_t {name}[{max(len(data), 1)}] = {{\n{body or '0'}\n}};\n"


def write_fs_image(out: Path, files: dict[str, bytes], stdin: bytes | None) -> None:
    """mg_fs_image.c: the --data files and the --stdin contents, in flash."""
    parts = ["/* Written by microgoose: the files the board's file tree starts with. */",
             "#include <stddef.h>", "#include <stdint.h>", '#include "mg_fs.h"', ""]
    entries = []
    for i, (name, data) in enumerate(files.items()):
        parts.append(_c_bytes(f"f{i}", data))
        entries.append(f"    {{{json.dumps(name)}, f{i}, {len(data)}u}},")
    parts.append("const mg_fs_file_t mg_fs_image[] = {")
    parts += entries or ["    {0, 0, 0}"]
    parts.append("};")
    parts.append(f"const int mg_fs_image_count = {len(files)};")
    if stdin is not None:
        parts.append(_c_bytes("in", stdin))
        parts.append("const uint8_t *const mg_fs_stdin = in;")
        parts.append(f"const size_t mg_fs_stdin_len = {len(stdin)}u;")
    else:
        parts.append("const uint8_t *const mg_fs_stdin = NULL;")
        parts.append("const size_t mg_fs_stdin_len = 0;")
    text = "\n".join(parts) + "\n"
    if not out.exists() or out.read_text(encoding="utf-8") != text:
        out.write_text(text, encoding="utf-8")


# ---------------------------------------------------------------------------
# Networking: `import net;`, WiFi credentials, the generated mg_config.c
# ---------------------------------------------------------------------------
WIFI_FILE = HOME / "wifi.json"
DEFAULT_HOSTNAME = "microgoose"
NET_GLUE = "mg_net_glue.h"


def _read_wifi_file() -> dict:
    if not WIFI_FILE.is_file():
        return {}
    try:
        return json.loads(WIFI_FILE.read_text(encoding="utf-8"))
    except ValueError:
        sys.exit(f"{WIFI_FILE} is not valid JSON; run `{command()} wifi SSID` again")


def _write_wifi_file(w: dict) -> None:
    """Readable only by this user: it holds the WiFi password and the update key."""
    WIFI_FILE.parent.mkdir(parents=True, exist_ok=True)
    tmp = WIFI_FILE.with_suffix(".tmp")
    fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    with os.fdopen(fd, "w", encoding="utf-8") as f:
        json.dump(w, f)
    os.replace(tmp, WIFI_FILE)


def wifi_settings() -> dict:
    """The saved WiFi network ({ssid, password, hostname}); MG_WIFI_SSID,
    MG_WIFI_PASSWORD and MG_HOSTNAME override it."""
    w = _read_wifi_file()
    for key, env in (("ssid", "MG_WIFI_SSID"), ("password", "MG_WIFI_PASSWORD"),
                     ("hostname", "MG_HOSTNAME")):
        if os.environ.get(env) is not None:
            w[key] = os.environ[env]
    return w


def save_wifi(ssid: str, password: str, hostname: str | None) -> Path:
    """Save the network the boards join. The update key, if there is one,
    stays: boards flashed with it keep taking updates."""
    w = {"ssid": ssid, "password": password}
    if hostname:
        w["hostname"] = hostname
    old = _read_wifi_file()
    if "ota_key" in old:
        w["ota_key"] = old["ota_key"]
    _write_wifi_file(w)
    return WIFI_FILE


def valid_hostname(name: str) -> str:
    if not re.fullmatch(r"[A-Za-z0-9](?:[A-Za-z0-9-]{0,30}[A-Za-z0-9])?", name):
        sys.exit(f"bad board name {name!r}: letters, digits and '-', at most 32")
    return name.lower()


def uses_net(staged: Path) -> bool:
    """Whether the staged program imports net, directly or through a module
    it imports. Other .goose files in its folder don't count: a folder such
    as examples/ holds many unrelated programs."""
    seen: set[Path] = set()
    todo = [staged]
    while todo:
        f = todo.pop()
        if f in seen or not f.is_file():
            continue
        seen.add(f)
        text = f.read_text(encoding="utf-8", errors="replace")
        for name in re.findall(r"^\s*import\s+(\w+)\s*;", text, re.M):
            if name == "net":
                return True
            todo.append(staged.parent / f"{name}.goose")
    return False


def _c_str(s: str) -> str:
    """A C string literal holding s's UTF-8 bytes (any byte, safely escaped)."""
    return '"' + "".join(f"\\{b:03o}" for b in s.encode()) + '"'


def last_build_file(target: str) -> Path:
    """What the last build for `target` was: what `flash` would send, and how."""
    return WS / "build" / f"last-{target}.json"


def last_build(target: str) -> dict:
    f = last_build_file(target)
    return json.loads(f.read_text(encoding="utf-8")) if f.is_file() else {}


def ota_key() -> str:
    """The key that signs updates sent over WiFi (64 hex digits): MG_OTA_KEY,
    or the one saved with the network, made on first use."""
    if os.environ.get("MG_OTA_KEY"):
        key = os.environ["MG_OTA_KEY"].strip().lower()
        if not re.fullmatch(r"[0-9a-f]{64}", key):
            sys.exit("MG_OTA_KEY must be 64 hex digits")
        return key
    w = _read_wifi_file()
    if not re.fullmatch(r"[0-9a-f]{64}", w.get("ota_key", "")):
        w["ota_key"] = secrets.token_hex(32)
        _write_wifi_file(w)
    return w["ota_key"]


SSH_DIR = HOME / "ssh"
SSH_IDENTITY = SSH_DIR / "id_ed25519"
AUTHORIZED_KEYS = HOME / "authorized_keys"
MAX_SSH_KEYS = 8


def ssh_identity(make: bool = True) -> Path | None:
    """The key this PC logs in to its boards with (~/.microgoose/ssh/id_ed25519),
    made with ssh-keygen on first use; None if there is none and it can't be
    made."""
    if SSH_IDENTITY.is_file() and SSH_IDENTITY.with_suffix(".pub").is_file():
        return SSH_IDENTITY
    keygen = shutil.which("ssh-keygen")
    if not make or not keygen:
        return None
    SSH_DIR.mkdir(parents=True, exist_ok=True)
    r = subprocess.run([keygen, "-q", "-t", "ed25519", "-N", "", "-C",
                        f"microgoose@{socket.gethostname()}", "-f", str(SSH_IDENTITY)],
                       capture_output=True, text=True)
    if r.returncode or not SSH_IDENTITY.is_file():
        print(f"microgoose: could not make an SSH key: {r.stderr.strip()}", file=sys.stderr)
        return None
    return SSH_IDENTITY


def ed25519_key(line: str) -> bytes | None:
    """The 32-byte key in an OpenSSH public key line ("ssh-ed25519 AAAA... comment"),
    or None for another kind of key or a line that isn't one."""
    f = line.split()
    if len(f) < 2 or f[0] != "ssh-ed25519":
        return None
    try:
        blob = base64.b64decode(f[1], validate=True)
    except (binascii.Error, ValueError):
        return None
    want = b"\x00\x00\x00\x0bssh-ed25519\x00\x00\x00\x20"
    if len(blob) != len(want) + 32 or not blob.startswith(want):
        return None
    return blob[len(want):]


def ssh_keys() -> list[bytes]:
    """The keys a board lets log in: this PC's own, then the ed25519 keys in
    ~/.microgoose/authorized_keys (one OpenSSH public key per line). At most
    MAX_SSH_KEYS."""
    keys: list[bytes] = []
    lines = []
    ident = ssh_identity()
    if ident:
        lines.append(ident.with_suffix(".pub").read_text(encoding="utf-8"))
    if AUTHORIZED_KEYS.is_file():
        for n, line in enumerate(AUTHORIZED_KEYS.read_text(encoding="utf-8").splitlines(), 1):
            if line.strip() and not line.lstrip().startswith("#"):
                if ed25519_key(line) is None:
                    print(f"microgoose: {AUTHORIZED_KEYS}:{n}: not an ssh-ed25519 key; "
                          "skipped", file=sys.stderr)
                lines.append(line)
    for line in lines:
        k = ed25519_key(line)
        if k and k not in keys:
            keys.append(k)
    if len(keys) > MAX_SSH_KEYS:
        print(f"microgoose: a board takes {MAX_SSH_KEYS} SSH keys; the rest are left out",
              file=sys.stderr)
    return keys[:MAX_SSH_KEYS]


def write_config(out: Path, networked: bool, hostname: str, program: str = "",
                 over_wifi: bool = False, stack_pool: int = 0) -> None:
    """mg_config.c: what a networked program's board needs before main().

    An image flashed over USB carries the WiFi network and the update key;
    the board keeps them in NVS. An image sent over WiFi carries neither: the
    board already has them, and the image crosses the network. Both carry
    the public keys that may log in over SSH. Programs without networking
    get nothing at all."""
    parts = ["/* Written by microgoose. It can hold the WiFi password: never commit it. */",
             '#include "microgoose.h"']
    if not networked:
        parts.append("void mg_cfg_boot(void) {}")
    else:
        w = {} if over_wifi else wifi_settings()
        if not over_wifi and not w.get("ssid"):
            sys.exit(f"no WiFi network saved: run `{command()} wifi YOUR-SSID` first "
                     "(or set MG_WIFI_SSID and MG_WIFI_PASSWORD)")
        key = b"" if over_wifi else bytes.fromhex(ota_key())
        ssh = ssh_keys()
        parts += ['#include "mg_net.h"',
                  f"const char mg_cfg_wifi_ssid[] = {_c_str(w.get('ssid', ''))};",
                  f"const char mg_cfg_wifi_password[] = {_c_str(w.get('password', ''))};",
                  f"const char mg_cfg_hostname[] = {_c_str(hostname)};",
                  f"const char mg_cfg_program[] = {_c_str(program)};",
                  "const unsigned char mg_cfg_ota_key[] = {"
                  + (",".join(str(b) for b in key) or "0") + "};",
                  f"const unsigned mg_cfg_ota_key_len = {len(key)};",
                  # Public keys: an update over WiFi brings them too.
                  "const unsigned char mg_cfg_ssh_keys[][32] = {"
                  + (",".join("{" + ",".join(str(b) for b in k) + "}" for k in ssh)
                     or "{0}") + "};",
                  f"const unsigned mg_cfg_ssh_key_count = {len(ssh)};",
                  # The main data stacks first, while internal RAM is in one piece.
                  # and data stacks leave WiFi its share of internal RAM from here on.
                  f"void mg_cfg_boot(void) {{ mg_heap_for_wifi(); "
                  f"mg_stack_pool_reserve({stack_pool}); mg_ota_boot(); }}"]
    text = "\n".join(parts) + "\n"
    if not out.exists() or out.read_text(encoding="utf-8") != text:
        out.write_text(text, encoding="utf-8")


def main_stack_bytes(c: str, reserve: int) -> int:
    """What the program's main data stacks take, from its generated C:
    one region per main data stack, each the reservation plus the guard zone
    (GS_STACK_GAP), rounded to the guard's 64-byte alignment."""
    m = re.search(r"gs_rt_init\(argc, argv, (\d+), (\d+), (\d+)\)", c)
    if not m:
        return 0
    return int(m.group(2)) * ((reserve + 64 + 63) // 64 * 64)


def emit(src: Path, reserve: int, debug: bool, target: str = "s3", data=(),
         stdin: Path | None = None, includes=(), net: bool = False,
         name: str | None = None, over_wifi: bool = False, worker_reserve: int = 0,
         worker_stack: int = 0, stack_report: bool = False) -> None:
    """Write the target's C for `src`. `over_wifi`: the image will be sent
    to the board over WiFi (--ota), so it carries no WiFi settings.
    `worker_reserve`: what each data stack of a worker reserves, 0 for
    `reserve`. `worker_stack`: a worker's native stack, 0 for the board's
    size (WORKER_STACK). `stack_report`: the build measures each data
    stack's use, for the report at the program's end and at stack_report()."""
    if not src.is_file():
        sys.exit(f"no such Goose program: {src}")
    # A region is whole pages of the runtime's: 4 KB where the system names
    # none (ESP-IDF), the MPU's 32-byte granule on the H7 (mg_h7.c).
    page = 4096 if TARGETS[target]["project"] == FW else 32
    if worker_reserve % page:
        sys.exit(f"--worker-reserve: {target} takes data stacks in multiples of "
                 f"{page // 1024}K" if page >= 1024 else
                 f"--worker-reserve: {target} takes data stacks in multiples of {page} bytes")
    if worker_stack and (worker_stack < WORKER_STACK_MIN or worker_stack % 16):
        sys.exit(f"--worker-stack: at least {WORKER_STACK_MIN // 1024}K, in multiples of 16 bytes "
                 f"(without it a worker's native stack is {WORKER_STACK // 1024}K)")
    sync_workspace()
    proj = TARGETS[target]["project"]
    headers = []
    for h in includes:
        hp = Path(h) if Path(h).is_absolute() else src.parent / h
        if not hp.is_file():
            sys.exit(f"--include {h}: no such header beside {src.name}")
        headers.append(hp)
    staged = stage(src)
    networked = net or over_wifi or uses_net(staged)
    if networked and proj != FW:
        sys.exit(f"networking (`import net;`, --net, --ota) needs WiFi: the ESP32 targets, "
                 f"not {target}")
    if uses_net(staged):
        headers.append(COMP / "include" / NET_GLUE)
    hostname = ""
    if networked:
        hostname = valid_hostname(name or wifi_settings().get("hostname") or DEFAULT_HOSTNAME)
    last_build_file(target).parent.mkdir(parents=True, exist_ok=True)
    last_build_file(target).write_text(json.dumps({"target": target, "program": src.name,
                                      "networked": networked, "over_wifi": over_wifi,
                                      "hostname": hostname}), encoding="utf-8")
    for hp in headers:   # the generated C includes them by name, from src/
        shutil.copyfile(hp, STAGE / hp.name)
        shutil.copyfile(hp, proj / "src" / hp.name)
    shown_as = {}                          # errors name the user's files, not the copies
    for f in src.parent.glob("*.goose"):
        for staged_name in (str(STAGE / f.name), (STAGE / f.name).as_posix()):
            shown_as[staged_name] = shown_path(f)
    c = generate_program(staged, proj / "src/app.c", reserve, debug,
                         tuple(hp.name for hp in headers), worker_reserve, shown_as, worker_stack,
                         stack_report)
    missing = missing_hal(c, proj) if proj != FW else []
    if stack_report and proj != FW and "mg_stack_report_on" not in port_source(proj):
        sys.exit(f"--stack-report: {target} doesn't measure its stacks yet")
    if missing:
        sys.exit(f"{src.name} uses {', '.join(missing)} from `import mcu;`, which {target} doesn't "
                 "have yet (docs/boards.md says what each board has)")
    if proj == FW:
        write_config(proj / "src/mg_config.c", networked, hostname, src.name, over_wifi,
                     main_stack_bytes(c, reserve))
    files = collect_data(src.parent, data)
    stdin_bytes = Path(stdin).read_bytes() if stdin else None
    write_fs_image(proj / "src/mg_fs_image.c", files, stdin_bytes)
    if networked:
        how = ("goes over WiFi to" if over_wifi
               else f"joins {wifi_settings()['ssid']} at boot as")
        print(f"[mg] {src.name} {how} {hostname}.local", flush=True)
    if files or stdin_bytes is not None:
        total = sum(map(len, files.values())) + len(stdin_bytes or b"")
        print(f"[mg] embedding {len(files)} file(s){' and stdin' if stdin else ''} "
              f"({max(1, total // 1024)} KB) in the board's file tree", flush=True)
    # The runtime must match the compiler that wrote the program.
    generate_runtime(RUNTIME, re.search(r"#define GS_RUNTIME_VERSION (\w+)", c).group(1))
    if proj != FW:
        # PlatformIO ports outside ESP-IDF get their own copies (it mangles
        # ../.. include paths): the runtime in src/, shared headers in include/.
        for f in (RUNTIME, COMP / "mg_fs.c", COMP / "mg_sync.c", COMP / "mg_qnode.c"):
            dst = proj / "src" / f.name
            if not dst.exists() or dst.read_bytes() != f.read_bytes():
                shutil.copy(f, dst)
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
        each = (f"{reserve // 1024} KB each" if not (worker_reserve and wr) else
                f"{reserve // 1024} KB each, a worker's {worker_reserve / 1024:g} KB")
        print(f"[mg] {src.name}: {m} data stacks, {mr} main regions, {wr} per worker; "
              f"{each} -> {(mr * (reserve + 64)) // 1024} KB for main")


MCU_EXTERN = re.compile(r'^extern fn (\w+)\(.*?=\s*"(mg_\w+)"', re.M)


def missing_hal(c: str, proj: Path) -> list[str]:
    """The `import mcu;` functions the program calls that a port outside
    ESP-IDF doesn't define (yet): an early port has only some. The
    generated C declares only the ones it calls."""
    names = {cn: gn for gn, cn in MCU_EXTERN.findall((WS / "lib/mcu.goose").read_text(encoding="utf-8"))}
    used = [cn for cn in names if re.search(rf"\b{cn}\(", c)]
    if not used:
        return []
    port = port_source(proj)
    return [names[cn] for cn in used if not re.search(rf"\b{cn}\s*\([^;{{]*\)\s*\{{", port)]


def _config_newer_than_build(target: str) -> bool:
    """True when the ESP-IDF build configuration changed after the last
    configure. PlatformIO does not re-run CMake when only a component's
    CMakeLists.txt changes (link flags such as --wrap), so such a build
    would link with stale flags."""
    proj = TARGETS[target]["project"]
    ninja = proj / ".pio/build" / TARGETS[target]["env"] / "build.ninja"
    if proj != FW or not ninja.exists():
        return False
    built = ninja.stat().st_mtime
    inputs = [*(WS / "components").rglob("CMakeLists.txt"), *(WS / "components").rglob("Kconfig"),
              *proj.glob("CMakeLists.txt"), *proj.glob("src/CMakeLists.txt"),
              *proj.glob("sdkconfig.defaults*")]
    return any(f.stat().st_mtime > built for f in inputs)


def pio_env(target: str, emulate: bool = False) -> str:
    """The PlatformIO environment a build for `target` uses: the emulator's
    own when it needs one (the Pico 2 W's, with its console on a UART)."""
    if emulate:
        return TARGETS[target].get("emulator", {}).get("env", TARGETS[target]["env"])
    return TARGETS[target]["env"]


def pio(target: str, *args, capture: bool = False, env: dict | None = None,
        emulate: bool = False):
    if _config_newer_than_build(target):
        print(f"[mg] the {target} build configuration changed; rebuilding from clean", flush=True)
        shutil.rmtree(TARGETS[target]["project"] / ".pio/build" / TARGETS[target]["env"])
        sdk = TARGETS[target]["project"] / f"sdkconfig.{TARGETS[target]['env']}"
        sdk.unlink(missing_ok=True)   # generated; regenerated from sdkconfig.defaults*
    cmd = [sys.executable, "-m", "platformio", "run", "-d", TARGETS[target]["project"],
           "-e", pio_env(target, emulate), *args]
    if env:
        env = {**os.environ, **env}
    if capture:
        return subprocess.run([str(c) for c in cmd], capture_output=True, text=True,
                              encoding="utf-8", errors="replace", env=env)
    return run(cmd, env=env)


def elf(target: str, emulate: bool = False) -> Path:
    return TARGETS[target]["project"] / ".pio/build" / pio_env(target, emulate) / "firmware.elf"


# ---------------------------------------------------------------------------
# Consoles
# ---------------------------------------------------------------------------
END_MARKS = ("[microgoose] program exited", "[microgoose] program ended",
             "Rebooting...", "abort() was called")


def launcher_runs(exe) -> bool:
    """False when Windows refuses to run the launcher pip made for the
    command. Smart App Control, and an organization's Application Control
    policy, block it on some PCs: the launcher is a small unsigned program
    made at install time. Python itself is signed, so `python -m microgoose`
    runs there."""
    if os.name != "nt":
        return True
    try:
        subprocess.run([str(exe), "--version"], capture_output=True, timeout=30)
    except OSError:
        return False
    except subprocess.TimeoutExpired:
        pass
    return True


def _python_m() -> str:
    exe = Path(sys.executable).name
    return f"{exe[:-4] if exe.lower().endswith('.exe') else exe} -m microgoose"


def command() -> str:
    """How to type this tool where it is installed: `microgoose` when a shell
    finds that name and the system runs it, else `python -m microgoose`. With
    the Microsoft Store's Python, and with `pip install --user`, pip puts the
    command in a folder that isn't on PATH."""
    exe = shutil.which("microgoose")
    return "microgoose" if exe and launcher_runs(exe) else _python_m()


def scripts_folder() -> Path | None:
    """The folder pip put the `microgoose` command in, or None when there is
    none (a checkout run with `python -m microgoose`)."""
    name = "microgoose.exe" if os.name == "nt" else "microgoose"
    for scheme in (sysconfig.get_default_scheme(), sysconfig.get_preferred_scheme("user")):
        try:
            folder = Path(sysconfig.get_path("scripts", scheme))
        except KeyError:
            continue
        if (folder / name).exists():
            return folder
    return None


def path_note() -> str:
    """What to tell someone whose shell can't run `microgoose`: why, and the
    way on from there. Empty when the command works, or isn't installed."""
    name = "microgoose.exe" if os.name == "nt" else "microgoose"
    found = shutil.which("microgoose")
    folder = scripts_folder()
    exe = found or (folder / name if folder else None)
    if not exe:
        return ""
    if not launcher_runs(exe):
        return ("[mg] Windows won't run the `microgoose` command on this PC. An Application "
                "Control policy\n(Smart App Control, on a home PC) blocks the launcher pip "
                f"made for it:\n    {exe}\n"
                f"Type `{_python_m()}` wherever the docs say `microgoose`. It is the same "
                "tool, run by Python itself.")
    if found:
        return ""
    if os.name == "nt":
        add = ("Run this in PowerShell, then open a new terminal:\n"
               '    [Environment]::SetEnvironmentVariable("Path", '
               '[Environment]::GetEnvironmentVariable("Path", "User") + '
               f'";{folder}", "User")')
    else:
        add = ("Put this line in your shell's startup file (~/.zshrc, ~/.bashrc or\n"
               "  ~/.profile), then open a new terminal:\n"
               f'    export PATH="{folder}:$PATH"')
    return (f"[mg] your shell won't find the `microgoose` command: pip put it in\n"
            f"    {folder}\n"
            "which is not on PATH. Either:\n"
            f"- type `{_python_m()}` wherever the docs say `microgoose`, or\n"
            f"- add that folder to PATH. {add}")


# ---------------------------------------------------------------------------
# Editor setup: VS Code with the Goose extension
# ---------------------------------------------------------------------------
# The Goose compiler is its own language server. It resolves `import mcu;` in
# the program's folder, then in its --stdlib folder, then in its own standard
# library, so pointing the extension's stdlibPath at lib/ makes `mcu`, `net`
# and Goose's own modules (std, os, math) all resolve, as they do in a build.
VSCODE_TASKS = (                      # label, the command's arguments after `microgoose`
    ("run on the board", ["run", "{main}", "--target", "{target}"]),
    ("build", ["build", "{main}", "--target", "{target}"]),
    ("monitor the board", ["monitor", "--target", "{target}"]),
    ("run in the emulator", ["run", "{main}", "--target", "{target}", "--emulate"]),
    ("files for Velxio (velxio.dev)", ["velxio", "{main}"]),
)


def task_command() -> list[str]:
    """What an editor's task runs for `microgoose`: the command where a shell
    finds it and Windows runs it, else this Python with -m, by its full path,
    since the editor's PATH may not be the shell's."""
    if not DEV and command() == "microgoose":
        return ["microgoose"]
    return [Path(sys.executable).as_posix(), "-m", "microgoose"]


def vscode_files(main: str, target: str) -> dict[str, dict]:
    """.vscode/settings.json and tasks.json for a program folder whose entry
    file is `main` (a name in that folder)."""
    settings = {
        "goose.compilerPath": GOOSE.as_posix(),
        "goose.stdlibPath": (TEMPLATES / "lib").as_posix(),
        "goose.entryFile": main,
        # Ctrl+Shift+B runs the default build task below, not the extension's
        # JIT run, which runs on this computer and has no board to call.
        "goose.useRunKeybindings": False,
    }
    cmd = task_command()
    tasks = []
    for label, args in VSCODE_TASKS:
        task = {"label": f"MicroGoose: {label}", "type": "process", "command": cmd[0],
                "args": cmd[1:] + [a.format(main=main, target=target) for a in args],
                "problemMatcher": "$goose" if "{main}" in args else []}
        if label == "run on the board":
            task["group"] = {"kind": "build", "isDefault": True}
        if DEV:                          # a checkout run with python -m, not a pip install
            task["options"] = {"env": {"PYTHONPATH": REPO.as_posix()}}
        tasks.append(task)
    return {"settings.json": settings, "tasks.json": {"version": "2.0.0", "tasks": tasks}}


def vscode_install_line() -> str:
    """The command that installs the Goose extension, which comes with the
    Goose compiler (it isn't on the Marketplace), or how to get it first."""
    vsix = GOOSE.parent / "vscode" / "goose-language.vsix"
    if not vsix.exists():
        return f"the Goose extension comes with the compiler: {command()} setup"
    path = f'"{vsix}"' if " " in str(vsix) else str(vsix)
    return f"the Goose extension, once: code --install-extension {path}"


def write_vscode(main: Path, target: str, force: bool = False) -> list[str]:
    """Write main's folder's .vscode files; one line about each. A file that
    is there and different is kept unless `force`."""
    folder = main.parent / ".vscode"
    lines = []
    for name, content in vscode_files(main.name, target).items():
        path = folder / name
        text = json.dumps(content, indent=4) + "\n"
        if path.exists() and path.read_text(encoding="utf-8") == text:
            lines.append(f"{path.as_posix()} is up to date")
        elif path.exists() and not force:
            lines.append(f"kept {path.as_posix()}: it is different (--force replaces it)")
        else:
            folder.mkdir(parents=True, exist_ok=True)
            path.write_text(text, encoding="utf-8")
            lines.append(f"wrote {path.as_posix()}")
    return lines


def find_port() -> str:
    """The ESP32 board's serial port: --port (which sets MG_PORT), or the one
    port here that looks like an ESP32 board's."""
    from serial.tools import list_ports
    if os.environ.get("MG_PORT"):
        return os.environ["MG_PORT"]
    ports = sorted(list_ports.comports(), key=lambda p: p.device)
    # Espressif native USB, WCH CH343 (the S3 board), Silicon Labs CP210x, FTDI.
    # Not the CH340 (1A86:7523): Arduino Nano clones use it too.
    found = [p.device for p in ports
             if p.vid in (0x303A, 0x10C4, 0x0403) or (p.vid == 0x1A86 and p.pid == 0x55D3)]
    if len(found) == 1:
        return found[0]
    if found:
        sys.exit(f"several ESP32 serial ports found ({', '.join(found)}): say which board with "
                 f"--port, e.g. --port {found[0]}")
    others = [f"{p.device} ({p.description})" for p in ports if p.vid]
    if others:
        sys.exit("no ESP32 serial port recognised. USB serial ports here: " + "; ".join(others)
                 + ". If one is the board (a CH340 isn't picked on its own: Arduino clones "
                 "use that chip too), name it with --port.")
    sys.exit("no ESP32 serial port found, and no USB serial port at all. Is the board plugged "
             "in, with a cable that carries data? Its USB chip (CP210x, CH340, CH343) may need "
             "a driver. If the port has an unusual name, give it with --port.")


def port_source(proj: Path) -> str:
    """A port's own C, for what it does and doesn't have yet."""
    return "".join(f.read_text(encoding="utf-8", errors="replace") for f in sorted((proj / "src").glob("*.c"))
                   if f.name not in ("app.c", "goose_runtime.c", "mg_fs_image.c"))


PICO_VID = 0x2E8A        # Raspberry Pi
PICOTOOL = PIO_HOME / "packages/tool-picotool-rp2040-earlephilhower" / (
    "picotool.exe" if sys.platform == "win32" else "picotool")


def pico_port() -> str | None:
    """The Pico's USB serial port: --port (MG_PORT), the one Raspberry Pi
    port here, or None when the board is in BOOTSEL mode (its bootloader,
    which picotool flashes and starts). Exits when there's neither."""
    from serial.tools import list_ports
    if os.environ.get("MG_PORT"):
        return os.environ["MG_PORT"]
    found = sorted(p.device for p in list_ports.comports() if p.vid == PICO_VID)
    if len(found) == 1:
        return found[0]
    if found:
        sys.exit(f"several Raspberry Pi serial ports found ({', '.join(found)}): say which "
                 f"board with --port, e.g. --port {found[0]}")
    if pico_in_bootsel():
        return None
    sys.exit("no Pico found: no Raspberry Pi serial port, and no board in BOOTSEL mode. Is it "
             "plugged in, with a cable that carries data? If its program has crashed, hold "
             "BOOTSEL while plugging it in.")


def pico_in_bootsel() -> bool:
    if not PICOTOOL.exists():          # PlatformIO fetches it with the first build
        return False
    try:
        r = subprocess.run([str(PICOTOOL), "info"], capture_output=True, text=True, timeout=20)
    except subprocess.TimeoutExpired:
        return False
    return r.returncode == 0


PICO_STUCK = ("the Pico at {port} doesn't answer: its program has stopped it. Unplug it, hold "
              "its BOOTSEL button while you plug it back in, and run the command again.")


def pico_to_bootsel(port: str) -> None:
    """Ask the running program, through the SDK's USB reset interface, to
    restart in BOOTSEL mode, where picotool flashes it. PlatformIO's own way
    (a 1200-baud touch of the port) waits forever on a board whose program
    has stopped its USB; this gives up and says what to do."""
    try:
        subprocess.run([str(PICOTOOL), "reboot", "-f", "-u"], capture_output=True, text=True,
                       timeout=20)
    except subprocess.TimeoutExpired:
        sys.exit(PICO_STUCK.format(port=port))
    deadline = time.time() + 8
    while time.time() < deadline:
        if pico_in_bootsel():
            return
        time.sleep(0.5)
    sys.exit(PICO_STUCK.format(port=port))


def flash_usb(target: str, capture: bool = False):
    """Flash the Pico with picotool. The program starts at once, and waits
    for the monitor (monitor_usb)."""
    port = pico_port()
    if port:
        pico_to_bootsel(port)
    return pio(target, "-t", "nobuild", "-t", "upload", capture=capture)


def monitor_usb(seconds, until_end, echo, reset=True):
    """The Pico's console over USB. The program waits up to 10 s after boot
    for the PC to open it (DTR on), so nothing it prints is lost. reset: start
    the program afresh first (from BOOTSEL mode too). The port comes back
    when the board restarts, such as after a fault it reports at the next
    boot (mg_rp2350.c), and the monitor follows it."""
    import serial
    from serial.tools import list_ports
    deadline = time.time() + seconds
    if reset:
        before = pico_port()
        try:
            r = subprocess.run([str(PICOTOOL), "reboot", *(["-f"] if before else [])],
                               capture_output=True, text=True, timeout=20)
        except subprocess.TimeoutExpired:
            sys.exit(PICO_STUCK.format(port=before))
        if r.returncode:
            sys.exit(f"couldn't restart the Pico: {(r.stdout + r.stderr).strip()}")
        # Its port goes away while it restarts: don't open the old one.
        gone_by = time.time() + 8
        while before and any(p.device == before for p in list_ports.comports()):
            if time.time() > gone_by:
                sys.exit(PICO_STUCK.format(port=before))
            time.sleep(0.05)
    conn = {"s": None, "shown": False}

    def read() -> bytes:
        if conn["s"] is None:              # (again) once the program runs
            ports = [p.device for p in list_ports.comports() if p.vid == PICO_VID]
            port = os.environ.get("MG_PORT") or (ports[0] if len(ports) == 1 else None)
            if not port:
                time.sleep(0.1)
                return b""
            try:
                s = serial.Serial(port, 115200, timeout=0.2)
                s.dtr = True               # what the program waits for
            except (serial.SerialException, OSError):
                time.sleep(0.2)
                return b""
            conn["s"] = s
            if echo and not conn["shown"]:
                print(f"[mg] monitoring {port} for up to {seconds:.0f}s", flush=True)
            conn["shown"] = True
        try:
            return conn["s"].read(4096)
        except (serial.SerialException, OSError):   # it restarted
            conn["s"].close()
            conn["s"] = None
            return b""

    try:
        return _drain(read, deadline - time.time(), until_end, echo)
    finally:
        if conn["s"] is not None:
            conn["s"].close()


def _drain(read, seconds, until_end, echo):
    # One decoder for the whole stream: a character whose bytes arrive in two
    # reads (a UTF-8 sequence cut by the read size) still decodes as itself.
    utf8 = codecs.getincrementaldecoder("utf-8")("replace")
    out, buf = [], ""

    def take(t):
        out.append(t)
        if echo and t:
            sys.stdout.write(t)
            sys.stdout.flush()

    deadline = time.time() + seconds
    while time.time() < deadline:
        b = read()
        if not b:
            continue
        t = utf8.decode(b)
        take(t)
        buf = (buf + t)[-4000:]
        if until_end and any(m in buf for m in END_MARKS):
            # The rest of the end line, or of a panic dump, may still be on
            # its way; it is shown too, not only returned.
            time.sleep(0.3)
            take(utf8.decode(read() or b""))
            break
    take(utf8.decode(b"", final=True))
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
RTT_AT = 0x20000000     # where OpenOCD looks for the RTT control block (64 bytes from here)


def openocd_rtt(target, seconds, until_end, echo, program: bool):
    """One OpenOCD session: (flash,) reset, attach RTT, stream it over TCP."""
    exe = OPENOCD / "bin" / ("openocd.exe" if sys.platform == "win32" else "openocd")
    if not exe.exists():
        sys.exit(f"OpenOCD not found at {exe}: build for --target {target} once first")
    cmds = ["init"]
    if program:
        cmds.append(f"program {{{elf(target).as_posix()}}} verify")
    cmds += ["reset run", "sleep 300",
             f'rtt setup {RTT_AT:#x} 64 "SEGGER RTT"', "rtt start",
             f"rtt server start {RTT_PORT} 0"]
    p = subprocess.Popen([str(exe), "-s", str(OPENOCD / "openocd/scripts"),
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


def find_emulator(tool: str) -> Path:
    """The emulator's executable: its MG_* variable, or its name on PATH."""
    e = EMULATORS[tool]
    exe = os.environ.get(e["var"]) or shutil.which(e["exe"])
    if not exe or not Path(exe).exists():
        sys.exit(f"{e['exe']} not found: install it from {e['get']} and put it on PATH, "
                 f"or set {e['var']} to the executable")
    return Path(exe)


def _renode_cmd(target, spec, exe, work, log) -> list:
    """Renode: load the ELF into its model of the chip. ports/<port>/renode/mg_rtt.py
    plays OpenOCD's part, copying what the program publishes in its RTT up
    buffer to the console file."""
    def at(p: Path) -> str:     # a path for the Renode monitor: a quoted string, spaces and all
        return '"' + p.resolve().as_posix() + '"'
    resc = work / f"{target}.resc"
    resc.write_text("\n".join([
        f'mach create "{target}"',
        f"machine LoadPlatformDescription @{spec['platform']}",
        f"sysbus LoadELF {at(elf(target))}",
        f"include {at(TARGETS[target]['project'] / 'renode/mg_rtt.py')}",
        f"mg_rtt {at(log)} {spec['rtt']:#x}",
        "start", ""]), encoding="utf-8")
    return [str(exe), "--disable-gui", "--plain", "-P", "-1", str(resc)]


def flash_image(target: str) -> bytes:
    """The whole flash chip as `pio -t upload` would leave it: bootloader,
    partition table and app at their offsets, 0xFF everywhere else."""
    spec = TARGETS[target]["emulator"]
    build = elf(target).parent
    image = bytearray(b"\xff" * spec["flash_size"])
    for offset, name in ((spec["bootloader"], "bootloader.bin"), (0x8000, "partitions.bin"),
                         (0x10000, "firmware.bin")):
        data = (build / name).read_bytes()
        image[offset:offset + len(data)] = data
    return bytes(image)


# Velxio (https://velxio.dev) runs ESP32 firmware in a browser, wired to parts
# on a canvas. Its classic ESP32 is the board it models most completely
# (the S3 machine has no radio), so that is the build it gets.
VELXIO_TARGET = "esp32"


def velxio_files(src: Path, out: Path) -> list[Path]:
    """What Velxio loads, from the last esp32 build of `src`: the flash image
    for File > Upload firmware and, when a diagram.json sits beside the
    program, its circuit as a project for File > Import project."""
    out.mkdir(parents=True, exist_ok=True)
    name = src.parent.name if src.stem == "main" else src.stem
    # Velxio pads an image back out to a whole flash chip with 0xFF, so the
    # erased tail need not be uploaded.
    image = out / f"{name}-esp32.bin"
    image.write_bytes(flash_image(VELXIO_TARGET).rstrip(b"\xff"))
    files = [image]
    for diagram in (src.with_name("diagram.json"), src.with_suffix(".diagram.json")):
        if diagram.is_file():
            json.loads(diagram.read_text(encoding="utf-8"))   # a broken one fails here, not in Velxio
            project = out / f"{name}-circuit.zip"
            with zipfile.ZipFile(project, "w", zipfile.ZIP_DEFLATED) as z:
                z.write(diagram, "diagram.json")
            files.append(project)
            break
    return files


# Espressif's QEMU keeps eFuses BLOCK0 to BLOCK10 in a file, in that order:
# BLOCK0 and BLOCK1 are 6 words, the others 8 (struct ESPEfuseBlocks in its
# include/hw/nvram/esp_efuse.h). Its docs make the file 1 KB.
EFUSE_IMAGE_SIZE = 1024
EFUSE_BLOCK_OFFSET = (0, 24) + tuple(48 + 32 * n for n in range(9))


def efuse_image(fields) -> bytes:
    """The eFuse file for Espressif's QEMU: every bit 0, as on a blank chip,
    except the given fields. Bit n of a block is bit n % 8 of its byte n // 8
    (the blocks are little-endian 32-bit words)."""
    bits = 0
    for name, block, first, width, value in fields:
        if not 0 <= value < 1 << width:
            raise ValueError(f"eFuse {name}: {value} doesn't fit in {width} bits")
        size = (6 if block < 2 else 8) * 32
        if first + width > size:
            raise ValueError(f"eFuse {name}: bits {first}..{first + width - 1} "
                             f"are past the end of BLOCK{block}")
        bits |= value << (EFUSE_BLOCK_OFFSET[block] * 8 + first)
    return bits.to_bytes(EFUSE_IMAGE_SIZE, "little")


def _qemu_cmd(target, spec, exe, work, log) -> list:
    """Espressif's QEMU: boot the flash image; UART0 goes to the console file.
    Paths are relative to `work` (QEMU's option syntax splits on commas)."""
    (work / f"{target}.flash.bin").write_bytes(flash_image(target))
    efuse = []
    if "efuse" in spec:
        # written each run: QEMU writes the program's eFuse burns back to it
        (work / f"{target}.efuse.bin").write_bytes(efuse_image(spec["efuse"]["fields"]))
        efuse = ["-drive", f"file={target}.efuse.bin,if=none,format=raw,id=efuse",
                 "-global", f"driver={spec['efuse']['driver']},property=drive,value=efuse"]
    return [str(exe), "-machine", spec["machine"], *spec["args"],
            "-display", "none", "-monitor", "none",
            "-drive", f"file={target}.flash.bin,if=mtd,format=raw", *efuse,
            "-serial", f"file:{log.name}"]


def _picoem_cmd(target, spec, exe, work, log) -> list:
    """mg-picoem (ports/rp2350/picoem): boot the flash image in picoem's
    RP2350; UART0 goes to the console file. Paths are relative to `work`,
    as for QEMU, so a launcher that runs it in a container can mount `work`."""
    image = work / f"{target}.flash.bin"
    image.write_bytes(elf(target, emulate=True).with_name("firmware.bin").read_bytes())
    # mg stops it at the end mark; its own limit only catches one left running
    return [str(exe), image.name, "--console", log.name, "--seconds", "3600"]


EMULATOR_CMDS = {"renode": _renode_cmd, "qemu": _qemu_cmd, "picoem": _picoem_cmd}


def emulator_for(target) -> tuple[dict, Path]:
    """The target's emulator and its executable, or an exit that says what
    is missing. `run --emulate` asks before it builds."""
    spec = TARGETS[target].get("emulator")
    if not spec:
        sys.exit(f"--target {target} has no emulator; targets that do: "
                 + ", ".join(t for t, v in TARGETS.items() if v.get("emulator")))
    return spec, find_emulator(spec["tool"])


def emulate(target, seconds, until_end, echo):
    """Run the last build in the target's emulator and stream its console.

    The firmware is the image that would be flashed. Emulators are functional,
    not cycle-accurate: output matches the board, timings don't."""
    spec, exe = emulator_for(target)
    tool = spec["tool"]
    if not elf(target, emulate=True).exists():
        sys.exit(f"no firmware at {elf(target, emulate=True)}: build it with "
                 f"`run --target {target} --emulate` first")
    work = WS / "build/emulate"
    work.mkdir(parents=True, exist_ok=True)
    log, tool_log = work / f"{target}.console.txt", work / f"{target}.{tool}.txt"
    log.unlink(missing_ok=True)
    cmd = EMULATOR_CMDS[tool](target, spec, exe, work, log)
    with open(tool_log, "wb") as out:
        p = subprocess.Popen(cmd, cwd=work, stdout=out, stderr=subprocess.STDOUT,
                             stdin=subprocess.DEVNULL)
    try:
        t0 = time.time()
        while not log.exists():
            if p.poll() is not None or time.time() - t0 > 60:
                sys.exit(f"{tool} didn't start the program; see {tool_log}")
            time.sleep(0.1)
        if echo:
            print(f"[mg] console from {tool} for up to {seconds:.0f}s", flush=True)
        with open(log, "rb") as f:
            def read():
                b = f.read(4096)
                if not b:
                    time.sleep(0.05)
                return b
            return _drain(read, seconds, until_end, echo)
    finally:
        p.kill()
        p.wait()


def flash(target, start: bool = True):
    """Write the last build to the board over USB. With start=False the chip
    stays in its bootloader, for a monitor whose reset starts the program:
    started here too, it would run twice (`mg run`)."""
    if last_build(target).get("over_wifi"):
        sys.exit("the last build is for sending over WiFi (it holds no WiFi settings): flash it "
                 "with --ota, or build it again without --ota for USB")
    if TARGETS[target]["console"] == "serial":
        # Always name the port: PlatformIO's guess can land on another board.
        pio(target, "-t", "upload", "--upload-port", find_port(),
            env=None if start else {"MG_UPLOAD_AFTER": "no-reset"})
    elif TARGETS[target]["console"] == "usb":
        flash_usb(target)
    # h7 flashes inside the same OpenOCD session that reads RTT (see monitor)


def monitor(seconds: float, target: str = "s3", until_end: bool = False,
            echo: bool = True, program: bool = False, emulator: bool = False,
            reset: bool = True) -> str:
    sys.stdout.reconfigure(errors="replace")   # Windows consoles choke on U+FFFD
    if emulator:
        return emulate(target, seconds, until_end, echo)
    if TARGETS[target]["console"] == "serial":
        return monitor_serial(seconds, until_end, echo)
    if TARGETS[target]["console"] == "usb":
        return monitor_usb(seconds, until_end, echo, reset)
    return openocd_rtt(target, seconds, until_end, echo, program)


# ---------------------------------------------------------------------------
# Over WiFi: updates (--ota) and the network console
# ---------------------------------------------------------------------------
OTA_PORT = 3232           # the board's update listener (mg_ota.c)
CONSOLE_PORT = 3233       # its network console (mg_console.c)


def board_host(target: str, host: str | None = None) -> str:
    """`host`, or the name the last build gave the board: NAME.local."""
    if host:
        return host
    name = (last_build(target).get("hostname") or wifi_settings().get("hostname")
            or DEFAULT_HOSTNAME)
    return f"{name}.local"


def board_address(target: str, host: str | None = None) -> str:
    """The board's IP address: `host` (a name or an address), or the name the
    last build gave it, NAME.local, found through mDNS."""
    host = board_host(target, host)
    try:
        return socket.getaddrinfo(host, OTA_PORT, socket.AF_INET, socket.SOCK_STREAM)[0][4][0]
    except OSError:
        sys.exit(f"cannot find {host} on the network. Is the board on and running a networked "
                 "program? Flash one over USB first, or give its address with --host.")


KNOWN_HOSTS = HOME / "known_hosts"
SSH_USER = "goose"         # the board takes any user name; the key is what counts


def _openssh(tool: str) -> str:
    exe = shutil.which(tool)
    if not exe:
        sys.exit(f"no `{tool}` here: install OpenSSH (on Windows: Settings > System > "
                 "Optional features > OpenSSH Client)")
    return exe


def _quiet_weak_crypto(ssh: str) -> list[str]:
    """OpenSSH 10.1 and later warn that curve25519 is not post-quantum. The
    board can't do ML-KEM yet; say it once in the docs, not on every login."""
    r = subprocess.run([ssh, "-G", "-o", "WarnWeakCrypto=no", "x"], capture_output=True)
    return ["-o", "WarnWeakCrypto=no"] if r.returncode == 0 else []


def ssh_options(target: str, host: str | None) -> tuple[list[str], str]:
    """OpenSSH options for logging in to the board with this PC's key, and
    the address to give it. Its host key is remembered under the board's
    name in ~/.microgoose/known_hosts, so a new IP address doesn't matter
    and a new host key does."""
    ident = ssh_identity()
    if not ident:
        sys.exit("no SSH key: microgoose makes one with ssh-keygen, which isn't here")
    name = board_host(target, host)
    ip = board_address(target, host)
    opts = ["-i", str(ident), "-o", "IdentitiesOnly=yes", "-o", f"HostKeyAlias={name}",
            "-o", f"UserKnownHostsFile={KNOWN_HOSTS}", "-o", "StrictHostKeyChecking=accept-new",
            *_quiet_weak_crypto(_openssh("ssh"))]
    return opts, ip


def host_key_changed(name: str, ip: str) -> bool:
    """True when the board at ip shows another host key than the one
    remembered for name. False when nothing is remembered or it can't tell."""
    scan = shutil.which("ssh-keyscan")
    if not scan or not KNOWN_HOSTS.exists():
        return False
    known = [f[1:3] for f in map(str.split, KNOWN_HOSTS.read_text(encoding="utf-8").splitlines())
             if f[:1] == [name]]
    if not known:
        return False
    r = subprocess.run([scan, "-T", "5", "-t", "ed25519", ip], capture_output=True, text=True)
    seen = [f[1:3] for f in map(str.split, r.stdout.splitlines()) if f and not f[0].startswith("#")]
    return bool(seen) and not any(k in known for k in seen)


def _after_ssh(code: int, target: str, host: str | None, ip: str) -> int:
    """OpenSSH's own words for a changed host key are an alarm with no way
    on. Say when it is expected and how to go on."""
    name = board_host(target, host)
    if code == 255 and host_key_changed(name, ip):
        print(f"[mg] {name} shows another host key than the one remembered for it. A board "
              "makes a new key when its flash is erased, and two boards can have one name.\n"
              "     If the fingerprint above is the one this board prints at boot over USB "
              "(`ssh: port 22, host key SHA256:...`), forget the old key and log in again:\n"
              f"       ssh-keygen -R {name} -f {KNOWN_HOSTS}", file=sys.stderr)
    return code


def run_ssh(target: str, host: str | None, command: list[str]) -> int:
    """`microgoose ssh`: a shell on the board, or one command."""
    opts, ip = ssh_options(target, host)
    tty = ["-t"] if not command and sys.stdin.isatty() else []
    r = subprocess.run([_openssh("ssh"), *opts, *tty, f"{SSH_USER}@{ip}", *command])
    return _after_ssh(r.returncode, target, host, ip)


def run_sftp(target: str, host: str | None, batch: str | None = None) -> int:
    """`microgoose sftp`: the board's files, interactively or from a batch file."""
    opts, ip = ssh_options(target, host)
    extra = ["-b", batch] if batch else []
    r = subprocess.run([_openssh("sftp"), *opts, *extra, f"{SSH_USER}@{ip}"])
    return _after_ssh(r.returncode, target, host, ip)


def _board_http(ip: str, method: str, path: str, body: bytes | None = None,
                headers: dict | None = None, timeout: float = 10) -> tuple[int, bytes]:
    import http.client
    c = http.client.HTTPConnection(ip, OTA_PORT, timeout=timeout)
    try:
        c.request(method, path, body=body, headers=headers or {})
        r = c.getresponse()
        return r.status, r.read()
    except OSError as e:
        sys.exit(f"the board at {ip} did not answer on port {OTA_PORT} ({e}): is it running "
                 "a networked program?")
    finally:
        c.close()


def _wait_for_board(ip: str, seconds: float) -> tuple[int, bytes]:
    """GET /info, retrying while the board is away: restarting, or in a crash
    loop, where it listens for a while after each restart."""
    import http.client
    deadline, said = time.time() + seconds, False
    while True:
        c = http.client.HTTPConnection(ip, OTA_PORT, timeout=3)
        try:
            c.request("GET", "/info")
            r = c.getresponse()
            return r.status, r.read()
        except OSError as e:
            if time.time() > deadline:
                sys.exit(f"the board at {ip} did not answer on port {OTA_PORT} ({e}): is it "
                         "running a networked program?")
            if not said:
                print(f"[mg] waiting for {ip} to answer (restarting?)", flush=True)
                said = True
            time.sleep(0.5)
        finally:
            c.close()


def sign(key_hex: str, message: str) -> str:
    """X-MG-Auth for `message`, as mg_ota.c checks it."""
    return hmac.new(bytes.fromhex(key_hex), message.encode(), hashlib.sha256).hexdigest()


def _nonce(ip: str) -> str:
    status, body = _board_http(ip, "GET", "/nonce")
    if status != 200:
        sys.exit(f"the board at {ip} gave no update challenge ({status})")
    return body.decode().strip()


def ota_flash(target: str, host: str | None = None) -> str:
    """Send the last build to the board over WiFi; returns the board's address."""
    lb = last_build(target)
    if not lb.get("over_wifi"):
        sys.exit("the last build is for USB (it holds the WiFi settings): build it again with "
                 "--ota to send it over WiFi")
    image = elf(target).with_name("firmware.bin").read_bytes()
    ip = board_address(target, host)
    status, info = _wait_for_board(ip, 60)
    try:
        was = json.loads(info)
    except ValueError:
        was = {}
    if status != 200 or was.get("microgoose") != 1:
        sys.exit(f"{ip} answers on port {OTA_PORT}, but not as a MicroGoose board")
    digest = hashlib.sha256(image).hexdigest()
    nonce = _nonce(ip)
    auth = sign(ota_key(), f"update {nonce} {len(image)} {digest}")
    print(f"[mg] sending {lb.get('program')} ({len(image) // 1024} KB) to {ip}, which runs "
          f"{was.get('program') or '?'} from {was.get('slot', '?')}", flush=True)
    t0 = time.time()
    import http.client
    c = http.client.HTTPConnection(ip, OTA_PORT, timeout=30)
    try:
        c.request("POST", "/update", body=image, headers={
            "Content-Type": "application/octet-stream", "X-MG-Nonce": nonce,
            "X-MG-SHA256": digest, "X-MG-Auth": auth})
        r = c.getresponse()
        status, body = r.status, r.read()
    except OSError as e:
        # The reply can be lost to the restart that follows it: ask the board.
        print(f"[mg] no reply to the update ({e}); asking the board what it runs", flush=True)
        time.sleep(2)
        _, info = _wait_for_board(ip, 60)
        try:
            now = json.loads(info)
        except ValueError:
            now = {}
        if now.get("program") == lb.get("program") and now.get("slot") != was.get("slot"):
            print(f"[mg] the board runs {now['program']} from {now['slot']}: updated", flush=True)
            return ip
        sys.exit(f"the update did not take: the board still runs {now.get('program', '?')} "
                 f"from {now.get('slot', '?')}")
    finally:
        c.close()
    if status != 200:
        hint = (" The board was flashed with another update key: flash it over USB once."
                if status == 403 else "")
        sys.exit(f"the board refused the update ({status}): "
                 f"{body.decode(errors='replace').strip()}.{hint}")
    print(f"[mg] sent in {time.time() - t0:.1f} s; the board restarts into it", flush=True)
    return ip


def ota_restart(ip: str) -> None:
    nonce = _nonce(ip)
    status, body = _board_http(ip, "POST", "/restart", b"", headers={
        "X-MG-Nonce": nonce, "X-MG-Auth": sign(ota_key(), f"restart {nonce}")})
    if status != 200:
        sys.exit(f"the board refused to restart ({status}): {body.decode(errors='replace')}")


def _keepalive(s: socket.socket) -> None:
    """Probe an idle connection every second or so: a board that reset sends
    no goodbye, but answers the probe with a reset once it is back."""
    s.setsockopt(socket.SOL_SOCKET, socket.SO_KEEPALIVE, 1)
    if hasattr(socket, "SIO_KEEPALIVE_VALS"):                        # Windows
        s.ioctl(socket.SIO_KEEPALIVE_VALS, (1, 2000, 1000))
    else:
        for opt, v in (("TCP_KEEPIDLE", 2), ("TCP_KEEPALIVE", 2), ("TCP_KEEPINTVL", 1),
                       ("TCP_KEEPCNT", 5)):
            if hasattr(socket, opt):
                s.setsockopt(socket.IPPROTO_TCP, getattr(socket, opt), v)


def monitor_net(ip: str, seconds: float, until_end: bool = False, echo: bool = True,
                settle: float = 0.0) -> str:
    """Read the board's network console. It replays what was printed since
    boot, so a program that started a moment ago is seen from its start;
    when the board restarts, the console reconnects to the new run."""
    sys.stdout.reconfigure(errors="replace")
    time.sleep(settle)                    # a board that is restarting: don't catch the old run
    deadline = time.time() + seconds
    # run: the board's run id; at: how far into that run's text we have shown.
    state = {"sock": None, "said": False, "run": None, "at": 0, "head": b"", "skip": 0}

    def connect():
        while time.time() < deadline:
            try:
                s = socket.create_connection((ip, CONSOLE_PORT), timeout=1)
            except OSError:
                time.sleep(0.5)           # restarting, or still joining the network
                continue
            _keepalive(s)
            s.settimeout(0.2)
            if echo and not state["said"]:
                print(f"[mg] console of {ip} over WiFi for up to {seconds:.0f}s", flush=True)
                state["said"] = True
            state["head"] = b""
            return s
        return None

    def header(line: bytes) -> None:
        """`[microgoose console] run=ID from=N`: skip what was shown already."""
        m = re.match(rb"\[microgoose console\] run=(\w+) from=(\d+)", line)
        if not m:
            return
        run, start = m.group(1), int(m.group(2))
        if run != state["run"]:
            state["run"], state["at"] = run, start
        state["skip"] = max(0, state["at"] - start)

    def read():
        if state["sock"] is None:
            state["sock"] = connect()
            if state["sock"] is None:
                return b""
        try:
            b = state["sock"].recv(4096)
        except TimeoutError:
            return b""
        except OSError:
            b = b""
        if not b:                         # closed, or keepalives found the board restarted
            state["sock"].close()
            state["sock"] = None
            if echo:
                print("\n[mg] the board restarted; reconnecting to its console", flush=True)
            return b""
        if state["head"] is not None:     # still reading the header line
            state["head"] += b
            if b"\n" not in state["head"]:
                return b""
            line, rest = state["head"].split(b"\n", 1)
            state["head"] = None
            if line.startswith(b"[microgoose console] "):
                header(line)
                b = rest
            else:                         # no header (an older board): it is all text
                b = line + b"\n" + rest
        if state["skip"]:
            n = min(state["skip"], len(b))
            state["skip"] -= n
            state["at"] += n
            b = b[n:]
        state["at"] += len(b)
        return b

    try:
        return _drain(read, max(0.0, deadline - time.time()), until_end, echo)
    finally:
        if state["sock"] is not None:
            state["sock"].close()
