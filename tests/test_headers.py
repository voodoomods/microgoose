# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
"""Every source file carries the licence and copyright header, and the
attribution files ship. Code vendored under a third_party/ folder keeps its
own authors' notices instead, and NOTICE names it. The run inputs saved under
bench/results stay as they were built from. Run: python -m pytest tests"""
import re
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
SOURCES = (".py", ".c", ".h", ".goose")
HEADER = ("SPDX-License-Identifier: Apache-2.0", "Copyright 2026 VoodooMods")


def tracked_files():
    if not shutil.which("git") or not (ROOT / ".git").exists():
        pytest.skip("needs a git checkout")
    out = subprocess.run(["git", "ls-files"], cwd=ROOT, capture_output=True, text=True, check=True)
    return out.stdout.split()


def third_party(f: str) -> bool:
    return "third_party" in Path(f).parts


def saved_result(f: str) -> bool:
    """bench/results keeps copies of the files each run was built from, as
    they were, generated and third-party ones included."""
    return f.startswith("bench/results/")


def test_every_source_file_has_the_header():
    missing = [f for f in tracked_files() if f.endswith(SOURCES) and not third_party(f)
               and not saved_result(f)
               and not all(h in (ROOT / f).read_text(encoding="utf-8")[:400] for h in HEADER)]
    assert not missing, (
        "add these two comment lines at the top of each file listed:\n"
        f"  SPDX-License-Identifier: Apache-2.0\n  Copyright 2026 VoodooMods\nmissing in: {missing}")


def test_attribution_files_exist_and_ship():
    assert "Apache License" in (ROOT / "LICENSE").read_text(encoding="utf-8")
    notice = (ROOT / "NOTICE").read_text(encoding="utf-8")
    assert "Copyright 2026 VoodooMods" in notice
    pyproject = (ROOT / "pyproject.toml").read_text(encoding="utf-8")
    assert 'license-files = ["LICENSE", "NOTICE"]' in pyproject


def test_vendored_code_keeps_its_licence_and_is_in_notice():
    """Each folder under a third_party/ holds its own licence, and NOTICE
    names it by path."""
    notice = (ROOT / "NOTICE").read_text(encoding="utf-8")
    folders = set()
    for f in tracked_files():
        parts = Path(f).parts
        if "third_party" in parts[:-2]:            # third_party/NAME/...file
            i = parts.index("third_party")
            folders.add(Path(*parts[:i + 2]))
    for d in sorted(folders):
        names = [p.name.upper() for p in (ROOT / d).iterdir()]
        licensed = any(n.startswith(("LICENSE", "LICENCE", "COPYING")) for n in names)
        assert licensed, f"{d} has no licence file"
        named = re.search(re.escape(d.as_posix()) + r"(?![\w/-])", notice)
        assert named, f"NOTICE does not name {d.as_posix()}"
