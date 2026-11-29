# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
"""`import mcu;` is the hardware module; `import esp;`, its 0.1 name, still works."""
import re
import subprocess
from pathlib import Path

import pytest

import microgoose.core as mg
from microgoose import cli

ROOT = Path(__file__).resolve().parents[1]
needs_goose = pytest.mark.skipif(not mg.GOOSE.exists(), reason="Goose compiler not installed")
OLD = re.compile(r"^\s*import\s+esp\s*;", re.M)


def test_examples_and_starter_use_the_new_name():
    for f in [*ROOT.glob("examples/*.goose"), *ROOT.glob("docs/*.md"), ROOT / "README.md"]:
        assert not OLD.search(f.read_text(encoding="utf-8")), f
    assert "import mcu;" in cli.STARTER and not OLD.search(cli.STARTER)


def test_the_old_name_is_only_an_alias():
    lines = [ln for ln in (ROOT / "lib/esp.goose").read_text(encoding="utf-8").splitlines()
             if ln.strip() and not ln.startswith("//")]
    assert lines == ["import mcu;"]


def _stage(tmp_path, monkeypatch, files):
    monkeypatch.setattr(mg, "STAGE", tmp_path / "stage")
    src = tmp_path / "src"
    src.mkdir()
    for name, text in files.items():
        (src / name).write_text(text, encoding="utf-8")
    return mg.stage(src / "main.goose")


@needs_goose
@pytest.mark.parametrize("imports", ["import esp;", "import mcu;", "import esp;\nimport mcu;"])
def test_either_name_builds(tmp_path, monkeypatch, capsys, imports):
    staged = _stage(tmp_path, monkeypatch, {
        "main.goose": imports + "\nfn main() { print(cpu_mhz(), free_heap()); }\n"})
    r = subprocess.run([str(mg.GOOSE), "check", staged.name], cwd=staged.parent,
                       capture_output=True, text=True)
    assert r.returncode == 0, r.stdout + r.stderr
    note = "`import esp;` is now `import mcu;`" in capsys.readouterr().err
    assert note == ("esp" in imports)


def test_a_program_with_its_own_esp_module_gets_no_note(tmp_path, monkeypatch, capsys):
    staged = _stage(tmp_path, monkeypatch, {
        "main.goose": "import esp;\nfn main() { hello(); }\n",
        "esp.goose": "fn hello() {}\n"})
    assert (staged.parent / "esp.goose").read_text(encoding="utf-8") == "fn hello() {}\n"
    assert "import mcu" not in capsys.readouterr().err
