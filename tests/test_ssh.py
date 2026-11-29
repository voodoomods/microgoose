# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 VoodooMods
"""The board's SSH server (mg_ssh.c, mg_ssh_shell.c, mg_sftp.c), built for
the PC by tests/ssh_host.c and driven with OpenSSH's own ssh and sftp.
Needs a C compiler (CC) and OpenSSH. Run: python -m pytest tests"""
import base64
import os
import secrets
import shlex
import shutil
import socket
import struct
import subprocess
import sys
import threading
import time
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
COMP = ROOT / "components/microgoose"
EXE = ".exe" if sys.platform == "win32" else ""


def _cc():
    if os.environ.get("CC"):
        return shlex.split(os.environ["CC"])
    for c in ("gcc", "clang", "cc"):
        if shutil.which(c):
            return [c]
    return None


HAVE_OPENSSH = all(shutil.which(t) for t in ("ssh", "sftp", "ssh-keygen"))
pytestmark = pytest.mark.skipif(_cc() is None or not HAVE_OPENSSH,
                                reason="needs a C compiler (CC) and OpenSSH")


def _free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def _pubkey(pub_file: Path) -> bytes:
    blob = base64.b64decode(pub_file.read_text().split()[1])
    return blob[-32:]


class Server:
    def __init__(self, exe: Path, keys: list[bytes], workdir: Path, window=0, max_packet=0,
                 flash: Path | None = None):
        self.port = _free_port()
        self.seed = secrets.token_hex(32)
        self.lines: list[str] = []
        env = dict(os.environ)
        if window:
            env.update(SSH_WINDOW=str(window), SSH_MAX_PACKET=str(max_packet))
        if flash:
            env["SSH_FLASH"] = str(flash)
        self.p = subprocess.Popen([str(exe), str(self.port), self.seed, *(k.hex() for k in keys)],
                                  stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                                  env=env)
        first = self.p.stdout.readline()
        assert first.startswith("ready "), first
        self.fingerprint = first.split()[1]
        threading.Thread(target=self._read, daemon=True).start()

    def _read(self):
        for line in self.p.stdout:
            self.lines.append(line.rstrip("\n"))

    def log(self, wait_for: str = "", seconds: float = 5) -> str:
        end = time.time() + seconds
        while wait_for and time.time() < end and not any(wait_for in x for x in self.lines):
            time.sleep(0.05)
        return "\n".join(self.lines)

    def stop(self):
        self.p.kill()
        self.p.wait()


@pytest.fixture(scope="module")
def built(tmp_path_factory):
    d = tmp_path_factory.mktemp("ssh")
    exe = d / f"ssh_host{EXE}"
    srcs = [ROOT / "tests/ssh_host.c", COMP / "mg_ssh.c", COMP / "mg_ssh_shell.c",
            COMP / "mg_sftp.c", COMP / "mg_fs.c", COMP / "third_party/monocypher/monocypher.c",
            COMP / "third_party/monocypher/monocypher-ed25519.c", COMP / "mg_fs_flash.c",
            COMP / "third_party/littlefs/lfs.c", COMP / "third_party/littlefs/lfs_util.c"]
    libs = ["-lws2_32"] if sys.platform == "win32" else []
    b = subprocess.run([*_cc(), "-O1", "-g", "-Wall", "-Wextra", "-Wno-unused-parameter",
                        "-Werror", "-DMG_BAREMETAL", f"-I{COMP / 'include'}",
                        f"-I{COMP / 'compat'}", f"-I{COMP / 'third_party/monocypher'}",
                        f"-I{COMP / 'third_party/littlefs'}", "-Wno-unused-function",
                        "-DLFS_NO_ERROR", "-DLFS_NO_WARN", "-DLFS_NO_DEBUG",
                        *map(str, srcs), *libs, "-o", str(exe)], capture_output=True, text=True)
    assert b.returncode == 0, b.stderr
    for name in ("key", "other"):
        subprocess.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-C", name,
                        "-f", str(d / name)], check=True)
    return d, exe


@pytest.fixture
def server(built):
    d, exe = built
    s = Server(exe, [_pubkey(d / "key.pub")], d)
    yield s
    s.stop()


def _weak_crypto_flag():
    """OpenSSH 10.1+ warns about key exchanges that aren't post-quantum."""
    r = subprocess.run(["ssh", "-G", "-o", "WarnWeakCrypto=no", "x"], capture_output=True)
    return ["-o", "WarnWeakCrypto=no"] if r.returncode == 0 else []


def _opts(d: Path, port: int, key: str = "key", port_flag="-p"):
    return ["-i", str(d / key), port_flag, str(port), "-o", "IdentitiesOnly=yes",
            "-o", "BatchMode=yes", "-o", "StrictHostKeyChecking=no",
            "-o", f"UserKnownHostsFile={d / 'known_hosts'}", "-o", "ConnectTimeout=10",
            *_weak_crypto_flag()]


def ssh(built, server, *cmd, key="key", extra=(), stdin=None, timeout=60):
    d, _ = built
    return subprocess.run(["ssh", *_opts(d, server.port, key), *extra, "dev@127.0.0.1", *cmd],
                          input=stdin, capture_output=True, timeout=timeout)


def sftp(built, server, batch: str, extra=()):
    d, _ = built
    (d / "batch").write_text(batch)
    return subprocess.run(["sftp", *_opts(d, server.port, port_flag="-P"), *extra,
                           "-b", str(d / "batch"), "dev@127.0.0.1"],
                          capture_output=True, text=True, timeout=120, cwd=d)


# ---- the transport and login ----
def test_sha256_matches_hashlib(built):
    """The core's own SHA-256, against Python's, over lengths around the
    block edges (it signs the key exchange, so a wrong one fails silently)."""
    import hashlib
    _, exe = built
    data = bytes((i * 7 + 1) & 0xFF for i in range(300))
    got = subprocess.run([str(exe), "--sha256"], capture_output=True, text=True,
                         check=True).stdout.split()
    assert got == [hashlib.sha256(data[:n]).hexdigest() for n in range(300)]


def test_exec_and_host_key(built, server):
    d, _ = built
    r = ssh(built, server, "info", extra=["-v"])
    assert r.returncode == 0, r.stderr.decode()
    assert r.stdout.decode() == "program: ssh_host.c\nchip: a PC\n"
    err = r.stderr.decode()
    assert "kex: algorithm: curve25519-sha256" in err
    assert f"Server host key: ssh-ed25519 {server.fingerprint}" in err
    assert "chacha20-poly1305@openssh.com" in err
    # What OpenSSH saved as the host key is the one the server holds.
    known = (d / "known_hosts").read_text()
    assert "ssh-ed25519" in known


def test_exit_status_of_a_failing_command(built, server):
    r = ssh(built, server, "cat", "nothing-here.txt")
    assert r.returncode == 1
    assert b"cat: nothing-here.txt:" in r.stdout
    assert ssh(built, server, "no-such-command").returncode == 127


def test_a_key_not_on_the_list_is_refused(built, server):
    r = ssh(built, server, "info", key="other")
    assert r.returncode == 255
    assert b"Permission denied (publickey)" in r.stderr
    assert "logged in" not in server.log()


def test_passwords_are_not_offered(built, server):
    d, _ = built
    r = subprocess.run(["ssh", *_opts(d, server.port), "-o", "PubkeyAuthentication=no",
                        "-o", "PasswordAuthentication=yes", "dev@127.0.0.1", "info"],
                       capture_output=True, timeout=30)
    assert r.returncode == 255
    assert b"Permission denied (publickey)" in r.stderr


def test_rekeying_mid_transfer(built, server):
    """RekeyLimit makes OpenSSH start a new key exchange every 16 KB: with
    strict key exchange the sequence numbers restart each time."""
    d, _ = built
    data = os.urandom(200_000)
    (d / "up.bin").write_bytes(data)
    r = sftp(built, server, "put up.bin /up.bin\nget /up.bin down.bin\n",
             extra=["-o", "RekeyLimit=16K", "-v"])
    assert r.returncode == 0, r.stdout + r.stderr
    assert (d / "down.bin").read_bytes() == data
    assert r.stderr.count("SSH2_MSG_KEXINIT sent") > 10


def test_a_flipped_bit_is_caught(built, server):
    """A proxy flips one bit in what the client sends, after the login: the
    server must notice (Poly1305) and drop the connection."""
    d, _ = built
    lsock = socket.socket()
    lsock.bind(("127.0.0.1", 0))
    lsock.listen(1)
    pport = lsock.getsockname()[1]
    flipped = threading.Event()

    def proxy():
        c, _ = lsock.accept()
        s = socket.create_connection(("127.0.0.1", server.port))
        sent = [0]

        def pipe(a, b, tamper):
            try:
                while True:
                    buf = bytearray(a.recv(65536))
                    if not buf:
                        break
                    if tamper and not flipped.is_set() and sent[0] > 6000:
                        buf[len(buf) // 2] ^= 0x10
                        flipped.set()
                    sent[0] += len(buf) if tamper else 0
                    b.sendall(buf)
            except OSError:
                pass
            for x in (a, b):
                try:
                    x.shutdown(socket.SHUT_RDWR)
                except OSError:
                    pass
        threading.Thread(target=pipe, args=(s, c, False), daemon=True).start()
        pipe(c, s, True)

    threading.Thread(target=proxy, daemon=True).start()
    (d / "noise.bin").write_bytes(os.urandom(50_000))
    (d / "batch").write_text("put noise.bin /noise.bin\n")
    r = subprocess.run(["sftp", *_opts(d, pport, port_flag="-P"), "-b", str(d / "batch"),
                        "dev@127.0.0.1"], capture_output=True, text=True, timeout=60, cwd=d)
    assert flipped.is_set()
    assert r.returncode != 0
    assert "failed its MAC check" in server.log("MAC check")


# ---- a raw client, for what OpenSSH would never send ----
def _packet(payload: bytes) -> bytes:
    pad = 8 - (5 + len(payload)) % 8
    if pad < 4:
        pad += 8
    return struct.pack(">IB", 1 + len(payload) + pad, pad) + payload + bytes(pad)


def _raw(server, *packets: bytes, seconds: float = 3) -> bytes:
    s = socket.create_connection(("127.0.0.1", server.port), timeout=seconds)
    s.sendall(b"SSH-2.0-test\r\n")
    for p in packets:
        s.sendall(_packet(p))
    got = b""
    try:
        while True:
            b = s.recv(4096)
            if not b:
                break
            got += b
    except (TimeoutError, ConnectionError):
        pass
    s.close()
    return got


def test_nothing_comes_before_the_key_exchange(server):
    """The first packet must be KEXINIT (strict key exchange): an IGNORE first
    ends the connection."""
    got = _raw(server, b"\x02" + struct.pack(">I", 0))
    assert got.startswith(b"SSH-2.0-MicroGoose")
    assert "connection ended: error" in server.log("connection ended")


def test_no_common_algorithms(server):
    def namelist(s):
        return struct.pack(">I", len(s)) + s
    kexinit = (b"\x14" + bytes(16) + namelist(b"diffie-hellman-group14-sha256")
               + namelist(b"rsa-sha2-256") + namelist(b"aes128-ctr") * 2
               + namelist(b"hmac-sha2-256") * 2 + namelist(b"none") * 2
               + namelist(b"") * 2 + b"\x00" + bytes(4))
    got = _raw(server, kexinit)
    assert b"no common algorithms" in got


def test_a_bad_version_line_is_dropped(server):
    s = socket.create_connection(("127.0.0.1", server.port), timeout=5)
    s.sendall(b"GET / HTTP/1.1\r\n\r\n")
    data = b""
    try:
        while True:
            b = s.recv(4096)
            if not b:
                break
            data += b
    except ConnectionError:       # closed with our bytes unread: some systems reset
        pass
    s.close()
    assert data.startswith(b"SSH-2.0-MicroGoose")
    assert "connection ended: error" in server.log("connection ended")


# ---- the shell ----
def test_shell_commands(built, server):
    r = ssh(built, server, "ls")
    assert r.returncode == 0 and b"hello.txt" in r.stdout
    assert ssh(built, server, "cat", "hello.txt").stdout == b"hello from the board's files\n"
    assert ssh(built, server, "mkdir", "box").returncode == 0
    assert ssh(built, server, "mv", "box", "crate").returncode == 0
    assert b"crate/" in ssh(built, server, "ls").stdout
    assert ssh(built, server, "rmdir", "crate").returncode == 0


def test_shell_reads_lines_without_a_terminal(built, server):
    r = ssh(built, server, extra=["-T"], stdin=b"ls\ncat hello.txt\nnosuch\n")
    out = r.stdout.decode()
    assert "hello.txt" in out and "hello from the board's files" in out
    assert "nosuch: no such command" in out
    assert r.returncode == 127                # the last command's status


def test_shell_with_a_terminal(built, server):
    r = ssh(built, server, extra=["-tt"], stdin=b"ls\rexit\r")
    out = r.stdout.decode()
    assert "microgoose> " in out and "hello.txt\r\n" in out
    assert r.returncode == 0


def test_log_streams_the_console(built, server):
    """`log` shows the history from its start and keeps following: it never
    ends by itself, so the test stops it."""
    d, _ = built
    p = subprocess.Popen(["ssh", *_opts(d, server.port), "dev@127.0.0.1", "log"],
                         stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    out = b""
    end = time.time() + 15
    while b"console line 39" not in out and time.time() < end:
        out += p.stdout.read1(4096)
    p.kill()
    p.wait()
    assert out.startswith(b"console line 0\n") and b"console line 39\n" in out


# ---- SFTP ----
def test_sftp_round_trip_and_folders(built, server):
    d, _ = built
    data = os.urandom(123_457)
    (d / "a.bin").write_bytes(data)
    r = sftp(built, server, "mkdir /data\nput a.bin /data/a.bin\nls -l /data\n"
                            "rename /data/a.bin /data/b.bin\nget /data/b.bin b.bin\n"
                            "get /hello.txt h.txt\nrm /data/b.bin\nrmdir /data\nls /\n")
    assert r.returncode == 0, r.stdout + r.stderr
    assert (d / "b.bin").read_bytes() == data
    assert (d / "h.txt").read_bytes() == b"hello from the board's files\n"
    assert "123457" in r.stdout


def test_sftp_files_are_the_shells_files(built, server):
    d, _ = built
    (d / "note.txt").write_bytes(b"written over sftp\n")
    assert sftp(built, server, "put note.txt /note.txt\n").returncode == 0
    assert ssh(built, server, "cat", "note.txt").stdout == b"written over sftp\n"


def test_sftp_errors(built, server):
    r = sftp(built, server, "get /missing.txt\n")
    assert r.returncode != 0
    assert "not found" in r.stdout + r.stderr


def test_small_window_as_on_a_board_without_psram(built):
    """The sizes a WROOM-32 uses: SFTP reads and writes shrink to fit, and a
    folder listing comes in several batches."""
    d, exe = built
    s = Server(exe, [_pubkey(d / "key.pub")], d, window=4096, max_packet=2048)
    try:
        data = os.urandom(70_001)
        (d / "s.bin").write_bytes(data)
        (d / "t.txt").write_bytes(b"small\n")
        long = "x" * 60
        puts = "".join(f"put t.txt /many/file-{i:02}-{long}.txt\n" for i in range(40))
        r = sftp(built, s, f"mkdir /many\n{puts}put s.bin /s.bin\nls -1 /many\n"
                           "get /s.bin back.bin\n")
        assert r.returncode == 0, r.stdout + r.stderr
        assert (d / "back.bin").read_bytes() == data
        listed = [x for x in r.stdout.splitlines() if "file-" in x and not x.startswith("sftp>")]
        assert len(listed) == 40, r.stdout
        out = ssh(built, s, "cat", "many/file-39-" + long + ".txt")
        assert out.returncode == 0 and out.stdout == b"small\n"
    finally:
        s.stop()


def test_files_in_flash_outlive_the_server(built, tmp_path):
    """flash/ keeps what SFTP and the shell put there when the board
    restarts (here, the server process); the rest of the tree starts over
    from the image."""
    d, exe = built
    chip = tmp_path / "chip.bin"
    chip.write_bytes(b"\xff" * 256 * 4096)
    data = os.urandom(150_000)
    (d / "keep.bin").write_bytes(data)
    s = Server(exe, [_pubkey(d / "key.pub")], d, flash=chip)
    try:
        r = sftp(built, s, "mkdir /flash/logs\nput keep.bin /flash/logs/keep.bin\n"
                           "put keep.bin /ram.bin\nls /\n")
        assert r.returncode == 0, r.stdout + r.stderr
        assert "flash" in r.stdout
        assert ssh(built, s, "mv", "hello.txt", "flash/hello.txt").returncode == 0
    finally:
        s.stop()
    for f in ("back.bin", "gone.bin"):
        (d / f).unlink(missing_ok=True)
    s = Server(exe, [_pubkey(d / "key.pub")], d, flash=chip)
    try:
        r = sftp(built, s, "get /flash/logs/keep.bin back.bin\n")
        assert r.returncode == 0, r.stdout + r.stderr
        assert (d / "back.bin").read_bytes() == data
        r = sftp(built, s, "get /ram.bin gone.bin\n")
        assert r.returncode != 0 and "not found" in r.stdout + r.stderr   # it was in RAM
        assert ssh(built, s, "cat", "flash/hello.txt").stdout == b"hello from the board's files\n"
        listing = ssh(built, s, "ls", "flash").stdout.decode()
        assert "logs/" in listing and "hello.txt" in listing, listing
        # The image's hello.txt is back in RAM too: it was moved, not deleted for good.
        assert ssh(built, s, "cat", "hello.txt").stdout == b"hello from the board's files\n"
    finally:
        s.stop()
