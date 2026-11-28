# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
"""Networking, the build side: `import net;` detection, saved WiFi settings
and the generated mg_config.c. Run: python -m pytest tests"""
import json
import os
import shlex
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from microgoose import core as mg  # noqa: E402


@pytest.fixture
def wifi_file(tmp_path, monkeypatch):
    f = tmp_path / "wifi.json"
    monkeypatch.setattr(mg, "WIFI_FILE", f)
    for env in ("MG_WIFI_SSID", "MG_WIFI_PASSWORD", "MG_HOSTNAME"):
        monkeypatch.delenv(env, raising=False)
    return f


def test_uses_net(tmp_path):
    (tmp_path / "net.goose").write_text("extern fn wifi_connect() -> bool;\n")
    main = tmp_path / "main.goose"
    main.write_text("import std;\nfn main() {}\n")
    assert not mg.uses_net(main)
    main.write_text("import std;\n  import net;\nfn main() {}\n")
    assert mg.uses_net(main)
    main.write_text("// import net; is a comment here\nimport network_tools;\n")
    assert not mg.uses_net(main)
    # Another program in the same folder (examples/ holds many) doesn't count...
    (tmp_path / "web.goose").write_text("import net;\nfn main() {}\n")
    assert not mg.uses_net(main)
    # ...but a module the program imports, at any depth, does.
    main.write_text("import std;\nimport helper;\n")
    (tmp_path / "helper.goose").write_text("import deeper;\n")
    (tmp_path / "deeper.goose").write_text("import net;\n")
    assert mg.uses_net(main)
    (tmp_path / "deeper.goose").write_text("import esp;\n")
    assert not mg.uses_net(main)


def test_save_and_read_wifi(wifi_file, monkeypatch):
    mg.save_wifi("Home Net", "s3cret-pass", "kitchen")
    assert json.loads(wifi_file.read_text()) == {
        "ssid": "Home Net", "password": "s3cret-pass", "hostname": "kitchen"}
    if os.name == "posix":
        assert wifi_file.stat().st_mode & 0o777 == 0o600
    monkeypatch.setenv("MG_WIFI_SSID", "Office")
    w = mg.wifi_settings()
    assert w["ssid"] == "Office" and w["password"] == "s3cret-pass"


@pytest.mark.parametrize("name,ok", [("microgoose", True), ("Board-7", True), ("-x", False),
                                     ("a_b", False), ("x" * 33, False), ("", False)])
def test_valid_hostname(name, ok):
    if ok:
        assert mg.valid_hostname(name) == name.lower()
    else:
        with pytest.raises(SystemExit):
            mg.valid_hostname(name)


def test_config_without_network_carries_no_password(wifi_file, tmp_path):
    mg.save_wifi("Home", "s3cret-pass", None)
    out = tmp_path / "mg_config.c"
    mg.write_config(out, net=False, boot=False, hostname="")
    text = out.read_text()
    assert "void mg_cfg_boot(void) {}" in text and "mg_net.h" not in text
    assert mg._c_str("s3cret-pass")[1:-1] not in text


def test_config_needs_a_saved_network(wifi_file, tmp_path):
    with pytest.raises(SystemExit, match="microgoose wifi"):
        mg.write_config(tmp_path / "mg_config.c", net=True, boot=True, hostname="microgoose")


def test_config_boot_hook(wifi_file, tmp_path):
    mg.save_wifi("Home", "s3cret-pass", None)
    out = tmp_path / "mg_config.c"
    mg.write_config(out, net=True, boot=True, hostname="microgoose")
    text = out.read_text()
    assert '#include "mg_net.h"' in text and "mg_net_wifi_start(" in text
    mg.write_config(out, net=True, boot=False, hostname="microgoose")
    assert "void mg_cfg_boot(void) {}" in out.read_text()


def _cc():
    cc = os.environ.get("CC")
    if cc:
        return shlex.split(cc)
    for c in ("gcc", "clang", "cc"):
        if shutil.which(c):
            return [c]
    return None


@pytest.mark.skipif(_cc() is None, reason="no C compiler (set CC)")
def test_config_strings_survive_c(wifi_file, tmp_path):
    """Any bytes in a network name or password come out of the C compiler intact."""
    ssid, password = 'Café "5G" \\ net', "päss\tw0rd?☃??="
    mg.save_wifi(ssid, password, None)
    cfg = tmp_path / "mg_config.c"
    mg.write_config(cfg, net=True, boot=False, hostname="board-1")
    inc = tmp_path / "inc"
    inc.mkdir()
    (inc / "microgoose.h").write_text("void mg_cfg_boot(void);\n")
    main = tmp_path / "main.c"
    main.write_text(
        '#include <stdio.h>\n'
        'extern const char mg_cfg_wifi_ssid[], mg_cfg_wifi_password[], mg_cfg_hostname[];\n'
        'void mg_cfg_boot(void);\n'
        'int main(void) { mg_cfg_boot(); fputs(mg_cfg_wifi_ssid, stdout); putchar(0);\n'
        '  fputs(mg_cfg_wifi_password, stdout); putchar(0); fputs(mg_cfg_hostname, stdout);\n'
        '  return 0; }\n')
    exe = tmp_path / "cfg.exe"
    subprocess.run([*_cc(), "-I", str(inc), str(cfg), str(main), "-o", str(exe)], check=True)
    out = subprocess.run([str(exe)], capture_output=True, check=True).stdout
    assert out == b"\0".join([ssid.encode(), password.encode(), b"board-1"])
