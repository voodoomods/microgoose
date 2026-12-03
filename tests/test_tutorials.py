# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
"""Every whole program in the tutorials compiles: a reader copies them as
they are. Run: python -m pytest tests/test_tutorials.py"""
import re
import shutil
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from microgoose import core as mg  # noqa: E402

FENCE = re.compile(r"^( *)```goose\n(.*?)^\1```", re.M | re.S)


def programs():
    """(page, line, source) for each goose block that is a whole program: it
    has a main(), and its braces close. The pages also show parts of one."""
    for page in sorted((ROOT / "docs/tutorials").glob("*.md")):
        text = page.read_text(encoding="utf-8")
        for m in FENCE.finditer(text):
            indent = len(m.group(1))
            src = "".join(line[indent:] if line.strip() else "\n"
                          for line in m.group(2).splitlines(keepends=True))
            if re.search(r"^fn main\(", src, re.M) and src.count("{") == src.count("}"):
                yield page.name, text.count("\n", 0, m.start()) + 1, src


PROGRAMS = list(programs())


def test_the_tutorials_have_programs():
    assert len(PROGRAMS) >= 12


@pytest.mark.parametrize("page, line, src", PROGRAMS,
                         ids=[f"{p}:{n}" for p, n, _ in PROGRAMS])
def test_tutorial_program_compiles(page, line, src, tmp_path):
    for lib in (ROOT / "lib").glob("*.goose"):      # what `import mcu;` finds
        shutil.copy(lib, tmp_path / lib.name)
    main = tmp_path / "main.goose"
    main.write_text(src, encoding="utf-8")
    mg.generate_program(main, tmp_path / "app.c", 16 * 1024)
