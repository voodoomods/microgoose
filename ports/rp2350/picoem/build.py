#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
"""Build mg-picoem, the Pico 2 W's `--emulate` runner, into a folder.

    python ports/rp2350/picoem/build.py OUT [cargo build options...]

OUT/picoem is picoem (github.com/0x4d44/picoem, MIT OR Apache-2.0) at the
commit below with picoem.patch applied; OUT/runner is this folder's crate.
Needs git and Rust 1.85 or later (picoem is edition 2024). Prints the
executable's path last: point MG_PICOEM at it. Options after OUT go to
`cargo build`, e.g. `--target x86_64-unknown-linux-musl`.
"""
import hashlib
import shutil
import subprocess
import sys
from pathlib import Path

PICOEM = "https://github.com/0x4d44/picoem"
COMMIT = "8e20a82e64ef0a416e21af20edd964138ecd41be"
HERE = Path(__file__).resolve().parent
PATCH = HERE / "picoem.patch"


def run(*cmd, cwd=None):
    print("+", " ".join(str(c) for c in cmd), flush=True)
    subprocess.run([str(c) for c in cmd], cwd=cwd, check=True)


def main():
    if len(sys.argv) < 2 or sys.argv[1].startswith("-"):
        sys.exit(__doc__)
    out = Path(sys.argv[1]).resolve()
    src = out / "picoem"
    # the commit and the patch it was given, so a changed patch starts afresh
    stamp = COMMIT + " " + hashlib.sha256(PATCH.read_bytes()).hexdigest()
    if not (src / ".mg-stamp").is_file() or (src / ".mg-stamp").read_text() != stamp:
        shutil.rmtree(src, ignore_errors=True)
        src.mkdir(parents=True)
        run("git", "init", "-q", cwd=src)
        # LF, as committed: the patch's context lines are LF
        run("git", "config", "core.autocrlf", "false", cwd=src)
        run("git", "fetch", "-q", "--depth", "1", PICOEM, COMMIT, cwd=src)
        run("git", "checkout", "-q", "FETCH_HEAD", cwd=src)
        run("git", "apply", PATCH, cwd=src)
        (src / ".mg-stamp").write_text(stamp)
    runner = out / "runner"
    (runner / "src").mkdir(parents=True, exist_ok=True)
    for f in ("Cargo.toml", "Cargo.lock", "src/main.rs"):
        shutil.copyfile(HERE / f, runner / f)
    extra = sys.argv[2:]
    run("cargo", "build", "--release", "--locked", *extra, cwd=runner)
    target = extra[extra.index("--target") + 1] if "--target" in extra else ""
    name = "mg-picoem.exe" if sys.platform == "win32" and not target else "mg-picoem"
    print(runner / "target" / target / "release" / name)


if __name__ == "__main__":
    main()
