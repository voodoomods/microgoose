"""Build the Goose bench image the way bench/run.py does (no flashing) and
keep the ELF: python build_elfs.py <worktree> <outdir> <target>..."""
import hashlib, os, shutil, sys
from pathlib import Path

wt, outdir = Path(sys.argv[1]), Path(sys.argv[2])
outdir.mkdir(parents=True, exist_ok=True)
os.chdir(wt)
sys.path.insert(0, str(wt))
from microgoose import core as mg  # noqa: E402

rev = os.popen(f'git -C "{wt}" rev-parse --short HEAD').read().strip()
src = wt / "bench/goose/bench.goose"
for target in sys.argv[3:]:
    mg.ensure_goose()
    mg.emit(src, mg.parse_size("16K"), False, target)
    r = mg.pio(target, capture=True)
    if r.returncode:
        sys.stdout.write((r.stdout + r.stderr)[-3000:])
        sys.exit(f"build {target} failed")
    elf = mg.elf(target)
    dst = outdir / f"{rev}-{target}.elf"
    shutil.copy(elf, dst)
    gen = list((mg.TARGETS[target]["project"]).rglob("app.c"))
    for g in gen:
        shutil.copy(g, outdir / f"{rev}-{target}-app.c")
    print(target, rev, hashlib.sha256(dst.read_bytes()).hexdigest(), flush=True)
