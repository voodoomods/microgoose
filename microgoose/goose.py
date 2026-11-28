# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
"""Locating, and on first use downloading, the Goose compiler.

MicroGoose does not redistribute Goose. It uses, in order:
  1. the binary named by the GOOSE environment variable;
  2. tools/goose/goose-<version>-<platform>/ in a git checkout of MicroGoose;
  3. MICROGOOSE_HOME/goose/goose-<version>-<platform>/, downloading the
     official release there on first use and refusing it unless its SHA-256
     matches the one pinned below.
"""
import hashlib
import os
import platform
import shutil
import stat
import sys
import tarfile
import tempfile
import urllib.request
import zipfile
from pathlib import Path

GOOSE_VERSION = "v2026.4"
RELEASES = f"https://github.com/aardappel/goose/releases/download/{GOOSE_VERSION}"

# SHA-256 of each official v2026.4 release archive (as published by GitHub).
ARCHIVES = {
    "windows-x64": ("zip", "87ceb0ff2394e0ac4154b6c6b865c084cadbf236558cc956b114f37d6e619cdb"),
    "linux-x64": ("tar.gz", "559ad7572df89fcd1273512d8679528bcdf876c252ec1f31608d3808b24125b3"),
    "macos-arm64": ("tar.gz", "8ef0b5a864a719bd095b8376bed069d0edc77a0ce8f3cb9d59fdf87291a3a922"),
    "macos-x64": ("tar.gz", "471beefd5787ff96b68c1a059ac4de0973a86a540efda9f2b084b540b5d73db0"),
}

_REPO = Path(__file__).resolve().parent.parent
_HOME = Path(os.environ.get("MICROGOOSE_HOME", Path.home() / ".microgoose"))


def host_platform() -> str | None:
    m = platform.machine().lower()
    x64, arm64 = m in ("x86_64", "amd64"), m in ("arm64", "aarch64")
    if sys.platform == "win32" and x64:
        return "windows-x64"
    if sys.platform.startswith("linux") and x64:
        return "linux-x64"
    if sys.platform == "darwin":
        return "macos-arm64" if arm64 else "macos-x64" if x64 else None
    return None


def _binary_in(folder: Path) -> Path:
    return folder / ("goose.exe" if sys.platform == "win32" else "goose")


def goose_path() -> Path:
    """Where the compiler is, or will be once downloaded."""
    if os.environ.get("GOOSE"):
        return Path(os.environ["GOOSE"])
    plat = host_platform() or "unsupported"
    name = f"goose-{GOOSE_VERSION}-{plat}"
    dev = _binary_in(_REPO / "tools/goose" / name)
    if dev.exists():
        return dev
    return _binary_in(_HOME / "goose" / name)


GOOSE = goose_path()


def _safe_extract(archive: Path, kind: str, dest: Path) -> None:
    dest = dest.resolve()
    if kind == "zip":
        with zipfile.ZipFile(archive) as z:
            for n in z.namelist():
                if not (dest / n).resolve().is_relative_to(dest):
                    raise RuntimeError(f"unsafe path in archive: {n}")
            z.extractall(dest)
    else:
        with tarfile.open(archive) as t:
            for m in t.getmembers():
                if not (dest / m.name).resolve().is_relative_to(dest) or m.issym() or m.islnk():
                    raise RuntimeError(f"unsafe entry in archive: {m.name}")
            if hasattr(tarfile, "data_filter"):    # Python 3.12+ (and patched 3.10/3.11)
                t.extractall(dest, filter="data")
            else:
                t.extractall(dest)


def ensure_goose() -> Path:
    """The compiler's path, downloading and verifying it first if needed."""
    path = goose_path()
    if path.exists():
        return path
    if os.environ.get("GOOSE"):
        sys.exit(f"GOOSE points at {path}, which does not exist")
    plat = host_platform()
    if plat is None:
        sys.exit(f"no Goose {GOOSE_VERSION} build for {sys.platform}/{platform.machine()}; "
                 "build Goose yourself and set GOOSE to the binary")
    kind, sha = ARCHIVES[plat]
    name = f"goose-{GOOSE_VERSION}-{plat}"
    url = f"{RELEASES}/{name}.{kind}"
    print(f"[mg] downloading the Goose compiler {GOOSE_VERSION} ({plat}) from {url}", flush=True)
    root = path.parent.parent
    root.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=root) as tmp:
        archive = Path(tmp) / f"{name}.{kind}"
        with urllib.request.urlopen(url, timeout=120) as r, open(archive, "wb") as f:
            shutil.copyfileobj(r, f)
        got = hashlib.sha256(archive.read_bytes()).hexdigest()
        if got != sha:
            sys.exit(f"Goose download failed verification: SHA-256 {got}, expected {sha}")
        unpacked = Path(tmp) / "x"
        _safe_extract(archive, kind, unpacked)
        src = unpacked / name
        if not _binary_in(src).exists():
            sys.exit(f"unexpected layout in {archive.name}: no {_binary_in(Path(name))}")
        if path.parent.exists():
            shutil.rmtree(path.parent)
        shutil.move(str(src), str(path.parent))
    if sys.platform != "win32":
        path.chmod(path.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)
    print(f"[mg] Goose compiler installed at {path.parent}", flush=True)
    return path
