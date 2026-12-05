"""mainpad.py WORKTREE KIND: on main, add what e53e7d1 adds besides code that
the WROOM never runs. KIND tls: one thread-local pointer, as t_worker is;
KIND bss16: 16 bytes of static RAM, as e53e7d1's statics take; KIND none
takes either away. Each is used by a function that runs nowhere, so the
linker keeps it."""
import re
import sys
from pathlib import Path

p = Path(sys.argv[1]) / "components" / "microgoose" / "mg_compat.c"
kind = sys.argv[2]
s = p.read_bytes().decode("utf-8")
crlf = "\r\n" in s
s = s.replace("\r\n", "\n")
s = re.sub(r"/\* layout probe:.*?/\* end of the layout probe \*/\n", "", s, flags=re.S)
anchor = '#include "microgoose.h"\n'
assert s.count(anchor) == 1
pads = {
    "tls": "static __thread void *volatile mg_probe_tls;\n"
           "__attribute__((used, noinline)) void *mg_layout_probe(void) { return mg_probe_tls; }\n",
    "bss16": "static volatile uint8_t mg_probe_bss[16];\n"
             "__attribute__((used, noinline)) int mg_layout_probe(void) { return mg_probe_bss[3]; }\n",
}
if kind != "none":
    s = s.replace(anchor, anchor + "/* layout probe: " + kind + " */\n" + pads[kind] + "/* end of the layout probe */\n")
if crlf:
    s = s.replace("\n", "\r\n")
p.write_bytes(s.encode("utf-8"))
print(f"mg_compat.c: {kind}")
