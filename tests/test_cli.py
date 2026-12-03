# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
"""What the command tells someone at their first steps: how to type it when
pip left it off PATH, and which serial port it means."""
import sys
from types import ModuleType, SimpleNamespace

import pytest

import microgoose.core as mg
from microgoose import cli


def port(device, vid, pid, description="USB Serial"):
    return SimpleNamespace(device=device, vid=vid, pid=pid, description=description)


CP210X = (0x10C4, 0xEA60)
CH343 = (0x1A86, 0x55D3)
CH340 = (0x1A86, 0x7523)


@pytest.fixture
def ports(monkeypatch):
    """Set the serial ports this computer shows. A stand-in for pyserial's
    port list, so the tests run where pyserial isn't installed (CI's unit job)."""
    list_ports = ModuleType("serial.tools.list_ports")
    tools = ModuleType("serial.tools")
    tools.list_ports = list_ports
    serial = ModuleType("serial")
    serial.tools = tools
    for name, module in (("serial", serial), ("serial.tools", tools),
                         ("serial.tools.list_ports", list_ports)):
        monkeypatch.setitem(sys.modules, name, module)
    monkeypatch.setenv("MG_PORT", "")       # so the variable is put back however a test leaves it
    monkeypatch.delenv("MG_PORT")

    def use(*found):
        list_ports.comports = lambda: list(found)
    use()
    return use


@pytest.fixture(autouse=True)
def launcher_allowed(monkeypatch):
    """Windows runs the launcher, unless a test says it is blocked."""
    monkeypatch.setattr(mg, "launcher_runs", lambda exe: True)


@pytest.fixture
def off_path(monkeypatch):
    """A shell that doesn't find `microgoose`, as after a Store Python install."""
    monkeypatch.setattr(mg.shutil, "which", lambda name: None)


# --- how to type the command -------------------------------------------------

def test_command_is_microgoose_when_the_shell_finds_it(monkeypatch):
    monkeypatch.setattr(mg.shutil, "which", lambda name: "/usr/bin/" + name)
    assert mg.command() == "microgoose"
    assert mg.path_note() == ""


@pytest.mark.parametrize("exe, typed", [
    ("C:/Store/python.exe", "python"), ("C:/Py/Python.EXE", "Python"),
    ("/usr/bin/python3", "python3"), ("/usr/bin/python3.12", "python3.12"),
])
def test_command_goes_through_python_when_it_is_off_path(monkeypatch, off_path, exe, typed):
    monkeypatch.setattr(sys, "executable", exe)
    assert mg.command() == f"{typed} -m microgoose"


def test_path_note_names_the_folder_and_both_ways_on(monkeypatch, off_path, tmp_path):
    monkeypatch.setattr(mg, "scripts_folder", lambda: tmp_path)
    monkeypatch.setattr(sys, "executable", "/usr/bin/python3")
    note = mg.path_note()
    assert str(tmp_path) in note
    assert "python3 -m microgoose" in note
    assert "PATH" in note


def test_a_blocked_launcher_is_said_so_on_path_or_off(monkeypatch, tmp_path):
    monkeypatch.setattr(mg, "launcher_runs", lambda exe: False)
    monkeypatch.setattr(sys, "executable", "C:/Store/python.exe")
    monkeypatch.setattr(mg, "scripts_folder", lambda: tmp_path)
    for found in ("C:/Scripts/microgoose.exe", None):
        monkeypatch.setattr(mg.shutil, "which", lambda name, found=found: found)
        note = mg.path_note()
        assert "Application Control" in note and "python -m microgoose" in note
        assert "add that folder to PATH" not in note       # it wouldn't help
        assert mg.command() == "python -m microgoose"


def test_path_note_is_empty_with_nothing_installed(monkeypatch, off_path):
    monkeypatch.setattr(mg, "scripts_folder", lambda: None)   # a checkout, python -m
    assert mg.path_note() == ""


def test_scripts_folder_finds_the_launcher(monkeypatch, tmp_path):
    name = "microgoose.exe" if mg.os.name == "nt" else "microgoose"
    (tmp_path / name).write_bytes(b"")
    monkeypatch.setattr(mg.sysconfig, "get_path", lambda what, scheme=None: str(tmp_path))
    assert mg.scripts_folder() == tmp_path
    (tmp_path / name).unlink()
    assert mg.scripts_folder() is None


def test_new_prints_a_next_step_that_works_here(monkeypatch, off_path, tmp_path, capsys):
    monkeypatch.setattr(sys, "executable", "C:/Store/python.exe")
    monkeypatch.chdir(tmp_path)
    cli.main(["new", "blinky", "--example", "blink"])
    out = capsys.readouterr().out
    assert "created blinky/main.goose" in out
    assert "python -m microgoose run blinky/main.goose" in out


def test_setup_says_when_the_command_is_off_path(monkeypatch, off_path, tmp_path, capsys):
    monkeypatch.setattr(cli, "ensure_goose", lambda: tmp_path / "goose")
    monkeypatch.setattr(mg, "scripts_folder", lambda: tmp_path / "Scripts")
    cli.main(["setup"])
    out = capsys.readouterr().out
    assert str(tmp_path / "Scripts") in out and "-m microgoose" in out


def test_setup_says_ready_when_it_is_on_path(monkeypatch, tmp_path, capsys):
    monkeypatch.setattr(cli, "ensure_goose", lambda: tmp_path / "goose")
    monkeypatch.setattr(mg.shutil, "which", lambda name: "/usr/bin/" + name)
    cli.main(["setup"])
    assert "on PATH: ready" in capsys.readouterr().out


def test_setup_says_neither_in_a_checkout_with_no_install(monkeypatch, off_path, tmp_path, capsys):
    monkeypatch.setattr(cli, "ensure_goose", lambda: tmp_path / "goose")
    monkeypatch.setattr(mg, "scripts_folder", lambda: None)
    cli.main(["setup"])
    assert "PATH" not in capsys.readouterr().out


# --- which serial port -------------------------------------------------------

def test_the_one_esp32_port_is_picked(ports):
    ports(port("COM7", *CH340), port("COM5", *CH343))
    assert mg.find_port() == "COM5"


def test_mg_port_wins(ports, monkeypatch):
    ports(port("COM5", *CH343))
    monkeypatch.setenv("MG_PORT", "COM9")
    assert mg.find_port() == "COM9"


def test_several_ports_name_them_and_the_option(ports):
    ports(port("COM5", *CH343), port("COM3", *CP210X))
    with pytest.raises(SystemExit) as e:
        mg.find_port()
    assert "COM3, COM5" in str(e.value) and "--port COM3" in str(e.value)


def test_a_ch340_alone_is_listed_not_picked(ports):
    ports(port("COM7", *CH340, "USB-SERIAL CH340 (COM7)"))
    with pytest.raises(SystemExit) as e:
        mg.find_port()
    assert "COM7 (USB-SERIAL CH340 (COM7))" in str(e.value) and "--port" in str(e.value)


def test_no_port_at_all_asks_about_the_cable(ports):
    ports(port("COM1", None, None, "Communications Port"))     # not USB
    with pytest.raises(SystemExit) as e:
        mg.find_port()
    assert "cable" in str(e.value) and "COM1" not in str(e.value)


@pytest.fixture
def no_build(monkeypatch):
    """Record the steps `run` takes instead of taking them."""
    steps = []
    monkeypatch.setattr(mg, "emit", lambda *a, **k: steps.append("emit"))
    monkeypatch.setattr(mg, "pio", lambda *a, **k: steps.append("pio"))
    monkeypatch.setattr(mg, "flash", lambda *a, **k: steps.append("flash " + mg.find_port()))
    monkeypatch.setattr(mg, "monitor", lambda *a, **k: steps.append("monitor"))
    return steps


def test_run_checks_the_port_before_it_builds(ports, no_build):
    ports(port("COM5", *CH343), port("COM3", *CP210X))
    with pytest.raises(SystemExit):
        cli.main(["run", "main.goose"])
    assert no_build == []


def test_port_option_picks_the_board(ports, no_build):
    ports(port("COM5", *CH343), port("COM3", *CP210X))
    cli.main(["run", "main.goose", "--target", "esp32", "--port", "COM3"])
    assert no_build == ["emit", "pio", "flash COM3", "monitor"]


def test_build_and_emulate_need_no_port(ports, no_build, monkeypatch):
    monkeypatch.setattr(mg, "emulator_for", lambda target: ({}, None))
    cli.main(["build", "main.goose"])
    cli.main(["run", "main.goose", "--emulate"])
    assert no_build == ["emit", "pio", "emit", "pio", "monitor"]


def test_emulate_checks_for_the_emulator_before_it_builds(ports, no_build, monkeypatch):
    monkeypatch.delenv("MG_QEMU", raising=False)
    monkeypatch.setattr(mg.shutil, "which", lambda name: None)
    with pytest.raises(SystemExit) as e:
        cli.main(["run", "main.goose", "--emulate"])
    assert "qemu-system-xtensa not found" in str(e.value) and no_build == []


def test_port_option_is_refused_on_the_h7(ports, no_build):
    with pytest.raises(SystemExit) as e:
        cli.main(["run", "main.goose", "--target", "h7", "--port", "COM3"])
    assert "ESP32" in str(e.value) and no_build == []


def test_the_h7_ignores_mg_port(ports, no_build, monkeypatch):
    monkeypatch.setenv("MG_PORT", "COM3")       # set for the ESP32s, as on a shared bench
    cli.main(["run", "main.goose", "--target", "h7"])
    assert no_build == ["emit", "pio", "monitor"]


# --- a board whose SSH host key changed ---------------------------------------

@pytest.fixture
def remembered(monkeypatch, tmp_path):
    """A known_hosts that remembers one key for microgoose.local, and a board
    that answers ssh-keyscan with the key given."""
    known = tmp_path / "known_hosts"
    known.write_text("microgoose.local ssh-ed25519 AAAAold\nwroom.local ssh-ed25519 AAAAw\n",
                     encoding="utf-8")
    monkeypatch.setattr(mg, "KNOWN_HOSTS", known)
    monkeypatch.setattr(mg.shutil, "which", lambda name: "/usr/bin/" + name)

    def board_shows(key):
        out = f"# 10.0.0.7:22 SSH-2.0-MicroGoose\n10.0.0.7 ssh-ed25519 {key}\n" if key else ""
        monkeypatch.setattr(mg.subprocess, "run",
                            lambda *a, **k: SimpleNamespace(returncode=0, stdout=out))
    return board_shows


def test_a_new_host_key_is_noticed(remembered):
    remembered("AAAAnew")
    assert mg.host_key_changed("microgoose.local", "10.0.0.7")


def test_the_remembered_key_is_not_a_change(remembered):
    remembered("AAAAold")
    assert not mg.host_key_changed("microgoose.local", "10.0.0.7")


def test_no_answer_or_no_memory_is_not_a_change(remembered):
    remembered("")
    assert not mg.host_key_changed("microgoose.local", "10.0.0.7")
    remembered("AAAAnew")
    assert not mg.host_key_changed("kitchen.local", "10.0.0.7")


def test_ssh_says_how_to_go_on_after_a_changed_key(remembered, monkeypatch, capsys):
    remembered("AAAAnew")
    monkeypatch.setattr(mg, "board_host", lambda target, host: "microgoose.local")
    assert mg._after_ssh(255, "s3", None, "10.0.0.7") == 255
    err = capsys.readouterr().err
    assert "ssh-keygen -R microgoose.local -f" in err and str(mg.KNOWN_HOSTS) in err
    assert mg._after_ssh(1, "s3", None, "10.0.0.7") == 1       # a command's own failure
    assert capsys.readouterr().err == ""
