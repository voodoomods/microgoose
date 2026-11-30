"""Stands in for renode.exe (MG_RENODE points at the .bat next to this):
runs Renode in Podman (docker.io/antmicro/renode) with the workspace
mounted at /ws. mg passes `--disable-gui --plain -P -1 <work>/<target>.resc`,
where <work> is <workspace>/build/emulate; the .resc's paths are rewritten
for the container. mg ends a run by killing the .bat's cmd.exe, which
leaves this script running, so it watches that parent and removes the
container once it's gone."""
import ctypes
import os
import subprocess
import sys
import threading
from pathlib import Path

IMAGE = "docker.io/antmicro/renode:latest"
LABEL = "mg-renode"

args = sys.argv[1:]
resc = Path(args[-1]).resolve()
ws = resc.parent.parent.parent                    # <ws>/build/emulate/<target>.resc
host = ws.as_posix()
text = resc.read_text(encoding="utf-8").replace(host, "/ws")
inner = resc.with_name(resc.stem + ".podman.resc")
inner.write_text(text, encoding="utf-8")

def podman(*a, **kw):
    return subprocess.run(["podman", *a], capture_output=True, text=True, **kw)

# A container left from an earlier run could still write to the console file.
old = podman("ps", "-aq", "--filter", f"label={LABEL}").stdout.split()
if old:
    podman("rm", "-f", *old)
for line in text.splitlines():                    # mg_rtt "<log>" 0x...: start it empty again
    if line.startswith("mg_rtt "):
        log = line.split('"')[1].replace("/ws", host, 1)
        Path(log).unlink(missing_ok=True)

name = f"mg-renode-{os.getpid()}"
cmd = ["podman", "run", "--rm", "--name", name, "--label", LABEL, "-v", f"{ws}:/ws",
       "-w", "/ws/build/emulate", IMAGE, "renode", *args[:-1], f"/ws/build/emulate/{inner.name}"]
p = subprocess.Popen(cmd, stdin=subprocess.DEVNULL)

def watch_parent():
    k = ctypes.windll.kernel32
    h = k.OpenProcess(0x00100000, False, os.getppid())   # SYNCHRONIZE
    if h:
        k.WaitForSingleObject(h, 0xFFFFFFFF)
    podman("rm", "-f", name)
    p.kill()
    os._exit(0)

threading.Thread(target=watch_parent, daemon=True).start()
sys.exit(p.wait())
