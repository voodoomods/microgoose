# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
"""`microgoose velxio`: the files the Velxio browser simulator loads, and the
examples that come with a circuit."""
import json
import re
import zipfile
from pathlib import Path

import pytest

import microgoose.core as mg
from microgoose import cli

ROOT = Path(__file__).resolve().parents[1]
EXAMPLES = sorted((ROOT / "examples/velxio").glob("*/main.goose"))
# Velxio's ESP32 DevKit V1 pin names besides the GPIO numbers.
ESP32_POWER = {"GND", "GND2", "3V3", "VIN"}
ESP32_GPIOS = {0, 1, 2, 3, 4, 5, 12, 13, 14, 15, 16, 17, 18, 19, 21, 22, 23, 25, 26, 27,
               32, 33, 34, 35, 36, 39}


@pytest.fixture
def image(monkeypatch):
    """A flash image as flash_image() makes one: the program, then 0xFF to the end."""
    data = b"\xe9" + bytes(range(1, 200)) + b"\xff" * 4000
    monkeypatch.setattr(mg, "flash_image", lambda target: data)
    return data


def test_the_image_is_the_flash_without_its_erased_tail(tmp_path, image):
    src = tmp_path / "blinky.goose"
    src.write_text("fn main() {}\n", encoding="utf-8")
    files = mg.velxio_files(src, tmp_path / "out")
    assert [f.name for f in files] == ["blinky-esp32.bin"]
    assert files[0].read_bytes() == image.rstrip(b"\xff")


def test_a_diagram_beside_main_becomes_the_project(tmp_path, image):
    folder = tmp_path / "lights"
    folder.mkdir()
    (folder / "main.goose").write_text("fn main() {}\n", encoding="utf-8")
    diagram = '{"version": 1, "parts": [], "connections": []}'
    (folder / "diagram.json").write_text(diagram, encoding="utf-8")
    files = mg.velxio_files(folder / "main.goose", tmp_path / "out")
    assert [f.name for f in files] == ["lights-esp32.bin", "lights-circuit.zip"]
    with zipfile.ZipFile(files[1]) as z:
        assert z.namelist() == ["diagram.json"]
        assert z.read("diagram.json").decode() == diagram


def test_a_broken_diagram_fails_here(tmp_path, image):
    src = tmp_path / "x.goose"
    src.write_text("fn main() {}\n", encoding="utf-8")
    (tmp_path / "x.diagram.json").write_text("{not json", encoding="utf-8")
    with pytest.raises(json.JSONDecodeError):
        mg.velxio_files(src, tmp_path / "out")


def test_the_command_parses():
    a = cli.build_parser().parse_args(["velxio", "main.goose", "--out", "d", "--reserve", "32K"])
    assert (a.cmd, a.src, a.out, a.reserve) == ("velxio", Path("main.goose"), Path("d"), "32K")


def test_new_copies_an_example_with_its_circuit(tmp_path, monkeypatch):
    monkeypatch.chdir(tmp_path)
    cli.main(["new", "lights", "--example", "velxio/traffic"])
    assert (tmp_path / "lights/main.goose").read_text(encoding="utf-8") == \
        (ROOT / "examples/velxio/traffic/main.goose").read_text(encoding="utf-8")
    assert (tmp_path / "lights/diagram.json").exists()


def test_new_lists_the_examples_with_circuits(tmp_path, monkeypatch):
    monkeypatch.chdir(tmp_path)
    with pytest.raises(SystemExit) as e:
        cli.main(["new", "x", "--example", "nope"])
    assert "velxio/traffic" in str(e.value) and "blink" in str(e.value)


def test_there_are_examples():
    assert {p.parent.name for p in EXAMPLES} >= {"traffic", "dimmer", "rainbow"}


@pytest.mark.parametrize("main", EXAMPLES, ids=lambda p: p.parent.name)
def test_each_circuit_is_wired_to_the_pins_its_program_uses(main):
    d = json.loads((main.parent / "diagram.json").read_text(encoding="utf-8"))
    parts = {p["id"]: p["type"] for p in d["parts"]}
    assert parts.get("esp32") == "board-velxio-esp32"
    gpios = set()
    for a, b, _color, _route in d["connections"]:
        for end in (a, b):
            part, pin = end.split(":", 1)
            assert part in parts, f"{end}: no part {part}"
            if part == "esp32":
                assert pin in ESP32_POWER or int(pin) in ESP32_GPIOS, end
                if pin.isdigit():
                    gpios.add(int(pin))
    # Every GPIO the circuit uses is a pin constant in the program.
    consts = {int(n) for n in re.findall(r"^let \w+ = (\d+);", main.read_text(encoding="utf-8"), re.M)}
    assert gpios and gpios <= consts, f"wired {sorted(gpios)}, the program names {sorted(consts)}"
