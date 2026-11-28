#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
"""32-bit conformance without a board: MicroGoose's C, built with gcc -m32.

    python tests/host32.py                  # default sample set
    python tests/host32.py 16_records       # just these
    python tests/host32.py --no-layout-fix  # show what ptr64_layout prevents

Each sample goes through the same pipeline as a board build (mg.generate_program
and mg.generate_runtime: stack reserve, Xtensa ABI fix, 64-bit layout fix),
is compiled for 32-bit x86 Linux, run, and its stdout compared byte for byte
with `goose run`. A 32-bit x86 host has 4-byte pointers like every MCU target,
so this catches layout and pipeline regressions in CI. It cannot catch
Xtensa- or MCU-specific problems; the board runs (tests/conformance.py) do.

Needs Linux with gcc and 32-bit support (Debian/Ubuntu: gcc-multilib).
"""
import argparse
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from conformance import DEFAULT, NEEDS, SAMPLES, reference  # noqa: E402

from microgoose import core as mg  # noqa: E402

OUT = ROOT / "build/host32"
# -msse2 -mfpmath=sse: IEEE doubles as on the PC and the boards; x87's 80-bit
# intermediates round 21_raytrace's shading differently.
CFLAGS = ["-m32", "-msse2", "-mfpmath=sse", "-O2", "-w", "-fno-tree-sra", "-fno-ipa-sra",
          "-DGS_STACK_GAP=4096"]


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("names", nargs="*")
    ap.add_argument("--reserve", default="64K")
    ap.add_argument("--no-layout-fix", action="store_true",
                    help="skip ptr64_layout, to show the failures it prevents")
    a = ap.parse_args()
    if a.no_layout_fix:
        mg.ptr64_layout = lambda c: c
    OUT.mkdir(parents=True, exist_ok=True)
    runtime_c = OUT / ("goose_runtime_nofix.c" if a.no_layout_fix else "goose_runtime.c")
    mg.generate_runtime(runtime_c)
    runtime_o = runtime_c.with_suffix(".o")
    mg.run(["gcc", *CFLAGS, "-c", runtime_c, "-o", runtime_o])

    failed = []
    for name in a.names or DEFAULT:
        src = SAMPLES / f"{name}.goose"
        ref = reference(name)
        need = NEEDS.get(name, {})
        app_c = OUT / f"{name}.c"
        exe = OUT / name
        reserve = max(mg.parse_size(a.reserve), mg.parse_size(need.get("reserve", "0")))
        mg.generate_program(src, app_c, reserve, includes=tuple(need.get("include", ())))
        b = subprocess.run(["gcc", *CFLAGS, f"-I{SAMPLES}", str(app_c), str(runtime_o), "-o", str(exe),
                            "-lm", "-lpthread"], capture_output=True, text=True)
        if b.returncode:
            print(f"{name:16} BUILD FAIL\n{b.stderr[-2000:]}", flush=True)
            failed.append(name)
            continue
        # In build/host32, with the sample's data files and its stdin.
        for d in need.get("data", ()):
            (OUT / d).parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(SAMPLES / d, OUT / d)
        stdin = (SAMPLES / need["stdin"]).read_text(encoding="utf-8") if "stdin" in need else ""
        r = subprocess.run([str(exe)], capture_output=True, text=True, encoding="utf-8",
                           errors="replace", timeout=120, cwd=OUT, input=stdin)
        ok = r.returncode == 0 and r.stdout == ref
        if not ok:
            (OUT / f"{name}.got.txt").write_text(r.stdout, encoding="utf-8")
            (OUT / f"{name}.ref.txt").write_text(ref, encoding="utf-8")
            failed.append(name)
        how = "PASS" if ok else f"FAIL (exit {r.returncode}{', output differs' if r.stdout != ref else ''})"
        print(f"{name:16} {how}", flush=True)
        if not ok and r.stderr:
            print("    " + r.stderr.strip().splitlines()[-1][:200], flush=True)
    print(f"\n{len(a.names or DEFAULT) - len(failed)} passed, {len(failed)} failed"
          + (f": {', '.join(failed)}" if failed else ""))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
