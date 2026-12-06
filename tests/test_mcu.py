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


C_TYPE = {"i32": "int32_t", "i64": "int64_t", "u32": "uint32_t", "f32": "float",
          "bool": "uint8_t", "u16[:]": "mg_sl_u16", "u8[:]": "mg_sl_u8",
          "const u8[:]": "mg_sl_u8", "i16[:]": "mg_sl_i16", "const i16[:]": "mg_sl_i16",
          "i32[:]": "mg_sl_i32", "const i32[:]": "mg_sl_i32", "": "void"}


def test_every_mcu_extern_has_its_c_on_every_port():
    """Each extern in lib/mcu.goose is declared in microgoose.h with the C
    types Goose passes, and defined by the ESP32 HAL, the H7 port and the
    Pico 2 W port. A drift only shows up as a link error, or worse a wrong
    ABI, in one firmware."""
    lib = (ROOT / "lib/mcu.goose").read_text(encoding="utf-8")
    header = (ROOT / "components/microgoose/include/microgoose.h").read_text(encoding="utf-8")
    ports = {p: (ROOT / p).read_text(encoding="utf-8")
             for p in ("components/microgoose/mg_hal.c", "ports/stm32h7/src/mg_h7.c",
                       "ports/rp2350/src/mg_hal.c")}
    externs = re.findall(r'^extern fn (\w+)\(([^)]*)\)(?:\s*->\s*([\w\[\]:]+))?\s*=\s*"(\w+)";',
                         lib, re.M)
    assert len(externs) == len(re.findall(r"^extern fn ", lib, re.M))
    protos = {m[1]: (m[0], m[2]) for m in re.findall(r"^(\w+) (mg_\w+)\(([^)]*)\);", header, re.M)}
    for name, params, ret, c in externs:
        assert c in protos, f"{name}: no {c} in microgoose.h"
        c_ret, c_params = protos[c]
        assert c_ret == C_TYPE[ret or ""], f"{c} returns {c_ret}, Goose says {ret}"
        g_types = [p.split(":", 1)[1].strip() for p in params.split(",") if p.strip()]
        c_types = [p.strip().rsplit(" ", 1)[0] for p in c_params.split(",")
                   if p.strip() and p.strip() != "void"]
        assert c_types == [C_TYPE[t] for t in g_types], f"{c}: {c_params} vs {params}"
        for path, src in ports.items():
            assert re.search(rf"^{re.escape(c_ret)} {c}\(", src, re.M), f"{path} lacks {c}"
