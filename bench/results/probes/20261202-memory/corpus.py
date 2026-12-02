"""corpus.py <worktree> <outdir>: generate the C of every Goose program in
the repo and print what own_globals decided for each worker entry."""
import contextlib
import io
import re
import sys
from pathlib import Path

W = Path(sys.argv[1]).resolve()
OUT = Path(sys.argv[2])
sys.path.insert(0, str(W))
from microgoose import core as mg  # noqa: E402

def rel(p):
    try:
        return p.relative_to(W)
    except ValueError:
        return Path("samples") / p.name


OUT.mkdir(parents=True, exist_ok=True)
progs = []
for d in ("tests/conformance", "tests/stress", "examples", "bench/goose"):
    progs += sorted((W / d).glob("*.goose"))
progs += sorted((mg.GOOSE.parent / "samples").glob("*.goose"))
tot = {"programs": 0, "with workers": 0, "entries": 0, "none": 0, "part": 0, "whole": 0, "failed": 0}
for src in progs:
    out = OUT / (src.parent.name + "__" + src.stem + ".c")
    buf = io.StringIO()
    try:
        with contextlib.redirect_stdout(buf):
            staged = mg.stage(src)
            headers = []
            if mg.uses_net(staged):
                headers.append(mg.NET_GLUE)
            hs = sorted(src.parent.glob(src.stem + ".h"))
            mg.generate_program(staged, out, 16384, False, tuple(h.name for h in hs))
    except SystemExit as e:
        tot["failed"] += 1
        print(f"FAILED {rel(src)}: {e} {buf.getvalue().strip()[:200]}")
        continue
    except Exception as e:  # noqa: BLE001
        tot["failed"] += 1
        print(f"FAILED {rel(src)}: {type(e).__name__} {e}")
        continue
    c = out.read_text(encoding="utf-8")
    tot["programs"] += 1
    entries = re.findall(r"^static void (gs_tmain_\w+)\(uint8_t \*p\) \{\n(.*?)^\}\n", c, re.M | re.S)
    if not entries:
        continue
    tot["with workers"] += 1
    note = buf.getvalue().strip()
    line = []
    for name, body in entries:
        tot["entries"] += 1
        if "gs_gl = MG_GL_NONE;" in body:
            tot["none"] += 1
            line.append(f"{name[9:]}: none")
        elif "mg_gl_part(0, sizeof(gs_globals_t));" in body:
            tot["whole"] += 1
            line.append(f"{name[9:]}: WHOLE")
        elif "mg_gl_part(lo, hi);" in body:
            tot["part"] += 1
            fs = re.findall(r"MG_GL_(?:LO|ADD)\((?:lo, hi, )?(\w+)\)", body)
            line.append(f"{name[9:]}: part {sorted(set(fs))}")
        else:
            line.append(f"{name[9:]}: ???")
    print(f"{rel(src)}: " + "; ".join(line) + (f"   [{note}]" if note and "[mg]" in note else ""))
print(tot)
