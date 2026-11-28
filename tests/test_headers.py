# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 voodoomods
"""Every source file carries the licence and copyright header, and the
attribution files ship. Run: python -m pytest tests"""
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
SOURCES = (".py", ".c", ".h", ".goose")
HEADER = ("SPDX-License-Identifier: Apache-2.0", "Copyright 2026 voodoomods")


def tracked_sources():
    if not shutil.which("git") or not (ROOT / ".git").exists():
        pytest.skip("needs a git checkout")
    out = subprocess.run(["git", "ls-files"], cwd=ROOT, capture_output=True, text=True, check=True)
    return [f for f in out.stdout.split() if f.endswith(SOURCES)]


def test_every_source_file_has_the_header():
    missing = [f for f in tracked_sources()
               if not all(h in (ROOT / f).read_text(encoding="utf-8")[:400] for h in HEADER)]
    assert not missing, (
        "add these two comment lines at the top of each file listed:\n"
        f"  SPDX-License-Identifier: Apache-2.0\n  Copyright 2026 voodoomods\nmissing in: {missing}")


def test_attribution_files_exist_and_ship():
    assert "Apache License" in (ROOT / "LICENSE").read_text(encoding="utf-8")
    notice = (ROOT / "NOTICE").read_text(encoding="utf-8")
    assert "Copyright 2026 voodoomods" in notice and "TRADEMARKS.md" in notice
    assert (ROOT / "TRADEMARKS.md").exists()
    pyproject = (ROOT / "pyproject.toml").read_text(encoding="utf-8")
    assert 'license-files = ["LICENSE", "NOTICE"]' in pyproject
