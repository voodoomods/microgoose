# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
"""The VS Code files `microgoose new` and `microgoose vscode` write: settings
that let the Goose extension's language server find `import mcu;`, and tasks
that build and run the program."""
import json
import subprocess
import sys
from pathlib import Path

import pytest

import microgoose.core as mg
from microgoose import cli

ROOT = Path(__file__).resolve().parents[1]


@pytest.fixture(autouse=True)
def plain_env(monkeypatch):
    monkeypatch.delenv("MG_TARGET", raising=False)
    monkeypatch.setattr(mg, "launcher_runs", lambda exe: True)


def vscode(folder: Path) -> tuple[dict, dict]:
    return tuple(json.loads((folder / ".vscode" / n).read_text(encoding="utf-8"))
                 for n in ("settings.json", "tasks.json"))


def default_task(tasks: dict) -> dict:
    (task,) = [t for t in tasks["tasks"] if t.get("group", {}).get("isDefault")]
    return task


def test_new_points_the_goose_extension_at_the_hardware_library(tmp_path, monkeypatch, capsys):
    monkeypatch.chdir(tmp_path)
    cli.main(["new", "hello"])
    settings, _ = vscode(tmp_path / "hello")
    lib = Path(settings["goose.stdlibPath"])
    assert (lib / "mcu.goose").is_file() and (lib / "net.goose").is_file()
    assert settings["goose.compilerPath"] == mg.GOOSE.as_posix()
    assert settings["goose.entryFile"] == "main.goose"
    assert settings["goose.useRunKeybindings"] is False    # Ctrl+Shift+B is our task
    out = capsys.readouterr().out
    assert "editor:  wrote hello/.vscode/settings.json" in out
    assert "Ctrl+Shift+B" in out


def test_ctrl_shift_b_runs_the_program_on_the_chosen_board(tmp_path, monkeypatch, capsys):
    monkeypatch.chdir(tmp_path)
    cli.main(["new", "hello", "--target", "h7"])
    _, tasks = vscode(tmp_path / "hello")
    task = default_task(tasks)
    assert task["args"][-4:] == ["run", "main.goose", "--target", "h7"]
    assert task["problemMatcher"] == "$goose"
    assert "--target h7   (or s3, esp32, pico2w)" in capsys.readouterr().out


def test_an_example_with_a_circuit_builds_for_velxios_board(tmp_path, monkeypatch, capsys):
    monkeypatch.chdir(tmp_path)
    cli.main(["new", "lights", "--example", "velxio/traffic"])
    out = capsys.readouterr().out
    assert "run lights/main.goose --target esp32" in out      # the board first
    assert "velxio lights/main.goose" in out
    _, tasks = vscode(tmp_path / "lights")
    assert default_task(tasks)["args"][-1] == "esp32"
    velxio = [t for t in tasks["tasks"] if "Velxio" in t["label"]]
    assert velxio and velxio[0]["args"][-2:] == ["velxio", "main.goose"]


def test_every_task_has_its_own_label_and_one_is_the_emulator(tmp_path):
    tasks = mg.vscode_files("main.goose", "s3")["tasks.json"]["tasks"]
    labels = [t["label"] for t in tasks]
    assert len(set(labels)) == len(labels)
    assert any(t["args"][-1] == "--emulate" for t in tasks)
    monitor = [t for t in tasks if "monitor" in t["args"]]
    assert monitor and monitor[0]["problemMatcher"] == []     # it prints no compiler errors


def test_tasks_use_the_command_where_the_shell_runs_it(monkeypatch):
    monkeypatch.setattr(mg, "DEV", False)
    monkeypatch.setattr(mg.shutil, "which", lambda name: "/usr/bin/" + name)
    task = mg.vscode_files("main.goose", "s3")["tasks.json"]["tasks"][0]
    assert task["command"] == "microgoose" and "options" not in task


@pytest.mark.parametrize("found, runs", [(None, True), ("C:/Scripts/microgoose.exe", False)])
def test_tasks_go_through_this_python_when_the_command_wont_run(monkeypatch, found, runs):
    monkeypatch.setattr(mg, "DEV", False)
    monkeypatch.setattr(mg.shutil, "which", lambda name: found)
    monkeypatch.setattr(mg, "launcher_runs", lambda exe: runs)
    exe = Path("Store") / "python.exe"
    monkeypatch.setattr(sys, "executable", str(exe))
    task = mg.vscode_files("main.goose", "s3")["tasks.json"]["tasks"][0]
    assert [task["command"]] + task["args"][:2] == ["Store/python.exe", "-m", "microgoose"]


def test_in_a_checkout_tasks_run_the_checkout(monkeypatch):
    monkeypatch.setattr(mg, "DEV", True)
    task = mg.vscode_files("main.goose", "s3")["tasks.json"]["tasks"][0]
    assert task["args"][:2] == ["-m", "microgoose"]
    assert task["options"]["env"]["PYTHONPATH"] == mg.REPO.as_posix()


def test_vscode_keeps_a_file_that_differs_unless_forced(tmp_path, capsys):
    main = tmp_path / "blink.goose"
    main.write_text("import mcu;\nfn main() {}\n", encoding="utf-8")
    cli.main(["vscode", str(main)])
    settings, _ = vscode(tmp_path)
    assert settings["goose.entryFile"] == "blink.goose"
    capsys.readouterr()

    cli.main(["vscode", str(main)])
    assert capsys.readouterr().out.count("is up to date") == 2

    cli.main(["vscode", str(main), "--target", "esp32"])
    out = capsys.readouterr().out
    assert "settings.json is up to date" in out and "kept" in out and "tasks.json" in out
    assert default_task(vscode(tmp_path)[1])["args"][-1] == "s3"

    cli.main(["vscode", str(main), "--target", "esp32", "--force"])
    assert default_task(vscode(tmp_path)[1])["args"][-1] == "esp32"


def test_new_says_how_to_install_the_extension_that_came_with_goose(tmp_path, monkeypatch, capsys):
    goose = tmp_path / "goose dir" / "goose.exe"
    (goose.parent / "vscode").mkdir(parents=True)
    monkeypatch.setattr(mg, "GOOSE", goose)
    monkeypatch.chdir(tmp_path)
    cli.main(["new", "hello"])
    assert "setup" in capsys.readouterr().out             # no compiler yet, so no extension
    (goose.parent / "vscode/goose-language.vsix").write_bytes(b"")
    cli.main(["vscode", "hello/main.goose"])
    vsix = goose.parent / "vscode" / "goose-language.vsix"
    assert f'code --install-extension "{vsix}"' in capsys.readouterr().out


def test_vscode_needs_the_program(tmp_path, monkeypatch):
    monkeypatch.chdir(tmp_path)
    with pytest.raises(SystemExit) as e:
        cli.main(["vscode"])
    assert "main.goose" in str(e.value)


# What the settings rely on: with lib/ as its --stdlib, the compiler finds
# MicroGoose's modules there and Goose's own (std, os, math) in its own library.
needs_goose = pytest.mark.skipif(not mg.GOOSE.exists(), reason="Goose compiler not installed")
PROGRAMS = sorted(ROOT.glob("examples/*.goose")) + sorted(ROOT.glob("examples/*/*/main.goose"))


@needs_goose
@pytest.mark.parametrize("src", PROGRAMS, ids=lambda p: p.relative_to(ROOT / "examples").as_posix())
def test_each_example_checks_clean_with_the_editors_library(src):
    r = subprocess.run([str(mg.GOOSE), "check", "--stdlib", str(mg.TEMPLATES / "lib"), str(src)],
                       capture_output=True, text=True)
    assert r.returncode == 0, r.stdout + r.stderr


@needs_goose
def test_the_starter_checks_clean_with_the_editors_library_and_not_without(tmp_path):
    src = tmp_path / "main.goose"
    src.write_text(cli.STARTER.format(path="main.goose"), encoding="utf-8")
    lib = ["--stdlib", str(mg.TEMPLATES / "lib")]
    without = subprocess.run([str(mg.GOOSE), "check", str(src)], capture_output=True, text=True)
    assert without.returncode != 0 and "cannot find the module mcu" in without.stdout + without.stderr
    assert subprocess.run([str(mg.GOOSE), "check", *lib, str(src)]).returncode == 0
