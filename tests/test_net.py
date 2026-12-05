# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
"""Networking, the build side: `import net;` detection, saved WiFi settings,
the generated mg_config.c, and updates over WiFi against a fake board.
Run: python -m pytest tests"""
import hashlib
import json
import os
import shlex
import shutil
import socket
import subprocess
import sys
import threading
import time
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from microgoose import core as mg  # noqa: E402


@pytest.fixture
def wifi_file(tmp_path, monkeypatch):
    f = tmp_path / "wifi.json"
    monkeypatch.setattr(mg, "WIFI_FILE", f)
    monkeypatch.setattr(mg, "SSH_DIR", tmp_path / "ssh")
    monkeypatch.setattr(mg, "SSH_IDENTITY", tmp_path / "ssh" / "id_ed25519")
    monkeypatch.setattr(mg, "AUTHORIZED_KEYS", tmp_path / "authorized_keys")
    for env in ("MG_WIFI_SSID", "MG_WIFI_PASSWORD", "MG_HOSTNAME", "MG_OTA_KEY"):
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
    (tmp_path / "deeper.goose").write_text("import mcu;\n")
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


def test_config_without_network_is_empty(wifi_file, tmp_path):
    mg.save_wifi("Home", "s3cret-pass", None)
    out = tmp_path / "mg_config.c"
    mg.write_config(out, networked=False, hostname="")
    text = out.read_text()
    assert "void mg_cfg_boot(void) {}" in text and "mg_net.h" not in text
    assert "mg_heap_for_wifi" not in text      # no WiFi: data stacks needn't leave its share
    assert mg._c_str("s3cret-pass")[1:-1] not in text


def test_config_needs_a_saved_network(wifi_file, tmp_path):
    with pytest.raises(SystemExit, match="microgoose wifi"):
        mg.write_config(tmp_path / "mg_config.c", networked=True, hostname="microgoose")


def test_config_for_usb_carries_the_settings(wifi_file, tmp_path):
    mg.save_wifi("Home", "s3cret-pass", None)
    out = tmp_path / "mg_config.c"
    mg.write_config(out, networked=True, hostname="microgoose", program="web.goose")
    text = out.read_text()
    assert "mg_ota_boot();" in text and mg._c_str("s3cret-pass") in text
    assert "mg_cfg_ota_key_len = 32;" in text
    # WiFi's share of RAM is claimed before the stack pool and WiFi itself
    assert "void mg_cfg_boot(void) { mg_heap_for_wifi(); mg_stack_pool_reserve(0); mg_ota_boot(); }" in text


def test_config_for_wifi_carries_no_secrets(wifi_file, tmp_path):
    mg.save_wifi("Home", "s3cret-pass", None)
    key = bytes.fromhex(mg.ota_key())
    out = tmp_path / "mg_config.c"
    mg.write_config(out, networked=True, hostname="microgoose", over_wifi=True)
    text = out.read_text()
    assert "mg_ota_boot();" in text and mg._c_str("Home") not in text
    assert mg._c_str("s3cret-pass")[1:-1] not in text
    assert "mg_cfg_ota_key_len = 0;" in text and ",".join(map(str, key)) not in text


def test_ota_key_is_made_once_and_survives_a_new_network(wifi_file, monkeypatch):
    mg.save_wifi("Home", "s3cret-pass", None)
    key = mg.ota_key()
    assert len(bytes.fromhex(key)) == 32 and mg.ota_key() == key
    mg.save_wifi("Office", "other-pass", "lab")
    assert mg.ota_key() == key
    monkeypatch.setenv("MG_OTA_KEY", "ab" * 32)
    assert mg.ota_key() == "ab" * 32
    monkeypatch.setenv("MG_OTA_KEY", "nope")
    with pytest.raises(SystemExit):
        mg.ota_key()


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
    """Any bytes in a network name or password, and the key, come out of the
    C compiler intact."""
    ssid, password = 'Café "5G" \\ net', "päss\tw0rd?☃??="
    mg.save_wifi(ssid, password, None)
    key = bytes.fromhex(mg.ota_key())
    cfg = tmp_path / "mg_config.c"
    mg.write_config(cfg, networked=True, hostname="board-1", program="web.goose")
    inc = tmp_path / "inc"
    inc.mkdir()
    (inc / "microgoose.h").write_text("#include <stddef.h>\nvoid mg_cfg_boot(void);\n"
                                      "void mg_stack_pool_reserve(size_t bytes);\n"
                                      "void mg_heap_for_wifi(void);\n")
    (inc / "mg_net.h").write_text("void mg_ota_boot(void);\n")
    main = tmp_path / "main.c"
    main.write_text(
        '#include <stdio.h>\n'
        'extern const char mg_cfg_wifi_ssid[], mg_cfg_wifi_password[], mg_cfg_hostname[],\n'
        '    mg_cfg_program[];\n'
        'extern const unsigned char mg_cfg_ota_key[]; extern const unsigned mg_cfg_ota_key_len;\n'
        'void mg_cfg_boot(void);\n'
        'void mg_ota_boot(void) {}\n'
        'void mg_stack_pool_reserve(size_t bytes) { (void)bytes; }\n'
        'void mg_heap_for_wifi(void) {}\n'
        'int main(void) { mg_cfg_boot(); fputs(mg_cfg_wifi_ssid, stdout); putchar(0);\n'
        '  fputs(mg_cfg_wifi_password, stdout); putchar(0); fputs(mg_cfg_hostname, stdout);\n'
        '  putchar(0); fputs(mg_cfg_program, stdout); putchar(0);\n'
        '  for (unsigned i = 0; i < mg_cfg_ota_key_len; i++) printf("%02x", mg_cfg_ota_key[i]);\n'
        '  return 0; }\n')
    exe = tmp_path / "cfg.exe"
    subprocess.run([*_cc(), "-I", str(inc), str(cfg), str(main), "-o", str(exe)], check=True)
    out = subprocess.run([str(exe)], capture_output=True, check=True).stdout
    assert out == b"\0".join([ssid.encode(), password.encode(), b"board-1", b"web.goose",
                              key.hex().encode()])


# ---- updates over WiFi, against a fake board that checks them as mg_ota.c does ----
class FakeBoard:
    def __init__(self, key_hex: str, consoles: list[bytes]):
        import http.server
        board = self
        self.key, self.nonce, self.images, self.restarts = key_hex, None, [], 0
        self.consoles = list(consoles)     # what each connection to the console gets

        class Handler(http.server.BaseHTTPRequestHandler):
            def log_message(self, *a):
                pass

            def reply(self, code, body):
                self.send_response(code)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def do_GET(self):
                if self.path == "/info":
                    self.reply(200, b'{"microgoose": 1, "program": "old.goose", "slot": "ota_0"}')
                elif self.path == "/nonce":
                    board.nonce = os.urandom(16).hex()
                    self.reply(200, board.nonce.encode())
                else:
                    self.reply(404, b"")

            def do_POST(self):
                nonce, board.nonce = board.nonce, None             # used up either way
                body = self.rfile.read(int(self.headers.get("Content-Length", 0)))
                if not nonce or self.headers.get("X-MG-Nonce") != nonce:
                    return self.reply(403, b"stale or missing nonce\n")
                sha = self.headers.get("X-MG-SHA256", "")
                msg = (f"update {nonce} {len(body)} {sha}" if self.path == "/update"
                       else f"restart {nonce}")
                if self.headers.get("X-MG-Auth") != mg.sign(board.key, msg):
                    return self.reply(403, b"bad signature\n")
                if self.path == "/update":
                    if hashlib.sha256(body).hexdigest() != sha:
                        return self.reply(400, b"the image does not match its SHA-256\n")
                    board.images.append(body)
                    return self.reply(200, b"updated; restarting\n")
                board.restarts += 1
                self.reply(200, b"restarting\n")

        self.http = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.console = socket.create_server(("127.0.0.1", 0))
        threading.Thread(target=self.http.serve_forever, daemon=True).start()
        threading.Thread(target=self._serve_console, daemon=True).start()

    def _serve_console(self):
        while True:
            try:
                c, _ = self.console.accept()
            except OSError:
                return
            with c:
                c.sendall(self.consoles.pop(0) if len(self.consoles) > 1 else self.consoles[0])
                time.sleep(0.2)

    def close(self):
        self.http.shutdown()
        self.console.close()


@pytest.fixture
def board(wifi_file, tmp_path, monkeypatch):
    mg.save_wifi("Home", "s3cret-pass", None)
    b = FakeBoard(mg.ota_key(), [b"[microgoose console] run=1a2b from=0\nhello from the board\n"
                                 b"[microgoose] program exited with code 0\n"])
    monkeypatch.setattr(mg, "OTA_PORT", b.http.server_address[1])
    monkeypatch.setattr(mg, "CONSOLE_PORT", b.console.getsockname()[1])
    image = tmp_path / "firmware.bin"
    image.write_bytes(os.urandom(5000))
    monkeypatch.setattr(mg, "elf", lambda target: tmp_path / "firmware.elf")
    monkeypatch.setattr(mg, "last_build", lambda target: {
        "over_wifi": True, "program": "web.goose", "hostname": "microgoose"})
    yield b, image
    b.close()


def test_ota_flash_sends_a_signed_image(board):
    b, image = board
    assert mg.ota_flash("s3", "127.0.0.1") == "127.0.0.1"
    assert b.images == [image.read_bytes()]


def test_ota_flash_with_another_key_is_refused(board, monkeypatch):
    b, _ = board
    monkeypatch.setenv("MG_OTA_KEY", "cd" * 32)
    with pytest.raises(SystemExit, match="403"):
        mg.ota_flash("s3", "127.0.0.1")
    assert b.images == []


def test_ota_flash_needs_an_image_built_for_wifi(board, monkeypatch):
    monkeypatch.setattr(mg, "last_build", lambda target: {"over_wifi": False})
    with pytest.raises(SystemExit, match="--ota"):
        mg.ota_flash("s3", "127.0.0.1")


def test_usb_flash_refuses_an_image_built_for_wifi(monkeypatch):
    monkeypatch.setattr(mg, "last_build", lambda target: {"over_wifi": True})
    with pytest.raises(SystemExit, match="--ota"):
        mg.flash("s3")


def test_ota_restart_and_console(board):
    b, _ = board
    mg.ota_restart("127.0.0.1")
    assert b.restarts == 1
    text = mg.monitor_net("127.0.0.1", 10, until_end=True, echo=False)
    assert text == "hello from the board\n[microgoose] program exited with code 0\n"


def test_console_reconnects_without_repeating(board):
    """A board that restarts mid-run (a crash) replays its run on the next
    connection; what was shown already is skipped."""
    b, _ = board
    b.consoles = [b"[microgoose console] run=77 from=0\nfirst\nsecond\n",
                  b"[microgoose console] run=77 from=0\nfirst\nsecond\nthe crash\n"
                  b"[microgoose] the board crashed: x (core 1). Rebooting...\n"]
    text = mg.monitor_net("127.0.0.1", 15, until_end=True, echo=False)
    assert text == ("first\nsecond\nthe crash\n"
                    "[microgoose] the board crashed: x (core 1). Rebooting...\n")


def test_console_shows_a_new_run_whole(board):
    b, _ = board
    b.consoles = [b"[microgoose console] run=01 from=0\nold run\n",
                  b"[microgoose console] run=02 from=0\nnew run\n"
                  b"[microgoose] program exited with code 0\n"]
    text = mg.monitor_net("127.0.0.1", 15, until_end=True, echo=False)
    assert text == "old run\nnew run\n[microgoose] program exited with code 0\n"


def test_console_without_a_header_is_all_text(board):
    b, _ = board
    b.consoles = [b"no header here\n[microgoose] program exited with code 0\n"]
    text = mg.monitor_net("127.0.0.1", 10, until_end=True, echo=False)
    assert text.startswith("no header here\n")


def test_build_ota_does_not_look_for_the_board(tmp_path, monkeypatch):
    from microgoose import cli
    src = tmp_path / "main.goose"
    src.write_text("import std;\nfn main() {}\n")
    built = []
    monkeypatch.setattr(mg, "emit", lambda *a, **k: built.append(k["over_wifi"]))
    monkeypatch.setattr(mg, "pio", lambda target, **k: None)

    def no_board(*a, **k):
        raise AssertionError("build --ota went looking for the board")
    for f in ("board_address", "ota_flash", "ota_restart", "monitor_net"):
        monkeypatch.setattr(mg, f, no_board)
    cli.main(["build", str(src), "--target", "s3", "--ota"])
    assert built == [True]


def test_every_net_extern_has_its_c():
    """lib/net.goose names a glue function for each extern; the glue calls
    mg_net.h. A name that drifts on either side only shows up as a link
    error in a firmware build, so check them here."""
    import re
    lib = (ROOT / "lib/net.goose").read_text(encoding="utf-8")
    glue = (ROOT / "components/microgoose/include/mg_net_glue.h").read_text(encoding="utf-8")
    header = (ROOT / "components/microgoose/include/mg_net.h").read_text(encoding="utf-8")
    externs = re.findall(r'^extern fn (\w+)\(.*?= "(\w+)";', lib, re.M | re.S)
    assert len(externs) == lib.count("\nextern fn ")    # each one matched, none merged
    defined = set(re.findall(r"^static \w+ (mg_g_\w+)\(", glue, re.M))
    for name, c in externs:
        assert c in defined, f"{name}: no {c} in mg_net_glue.h"
    declared = set(re.findall(r"\b(mg_(?:net|mqtt)_\w+)\(", header))
    for called in set(re.findall(r"\b(mg_(?:net|mqtt)_\w+)\(", glue)):
        assert called in declared, f"mg_net_glue.h calls {called}, which mg_net.h lacks"


# ---- SSH keys in the image ----
ED_LINE = ("ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIGUvVv5mY1h0bHkHj3uGs3V4x3ZPcR1aPMA2hTk1wE2N "
           "someone@laptop")


def test_ed25519_key_reads_openssh_lines():
    import base64
    k = mg.ed25519_key(ED_LINE)
    assert k == base64.b64decode(ED_LINE.split()[1])[19:] and len(k) == 32
    assert mg.ed25519_key("ssh-rsa AAAAB3NzaC1yc2EAAAADAQABAAABAQ x") is None
    assert mg.ed25519_key("ssh-ed25519 not-base64!") is None
    assert mg.ed25519_key("ssh-ed25519 AAAAC3NzaC1lZDI1NTE5") is None   # no key in it
    assert mg.ed25519_key("") is None


def test_config_carries_the_ssh_keys(wifi_file, tmp_path, monkeypatch, capsys):
    monkeypatch.setattr(mg, "ssh_identity", lambda make=True: None)
    (tmp_path / "authorized_keys").write_text(
        f"# mine\n{ED_LINE}\nssh-rsa AAAAB3NzaC1yc2E x\n{ED_LINE}\n")
    mg.save_wifi("Home", "s3cret-pass", None)
    for over_wifi in (False, True):
        out = tmp_path / "mg_config.c"
        mg.write_config(out, networked=True, hostname="microgoose", over_wifi=over_wifi)
        text = out.read_text()
        key = ",".join(map(str, mg.ed25519_key(ED_LINE)))
        assert "mg_cfg_ssh_keys[][32] = {{" + key + "}};" in text   # once: duplicates dropped
        assert "mg_cfg_ssh_key_count = 1;" in text
    assert "authorized_keys:3: not an ssh-ed25519 key" in capsys.readouterr().err


@pytest.mark.skipif(shutil.which("ssh-keygen") is None, reason="no ssh-keygen")
def test_ssh_identity_is_made_once(wifi_file):
    ident = mg.ssh_identity()
    assert ident and ident.is_file()
    pub = ident.with_suffix(".pub").read_text()
    assert mg.ssh_identity() == ident and ident.with_suffix(".pub").read_text() == pub
    assert mg.ssh_keys() == [mg.ed25519_key(pub)]
