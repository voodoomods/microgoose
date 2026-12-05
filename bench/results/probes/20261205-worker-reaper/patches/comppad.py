"""comppad.py WORKTREE N: put an unused function of N nops at the top of
mg_compat.c, after its includes (N = 0 takes it away). It runs nowhere; it
only moves mg_compat.c's own code, and what the linker places after it."""
import re
import sys
from pathlib import Path

p = Path(sys.argv[1]) / "components" / "microgoose" / "mg_compat.c"
n = int(sys.argv[2])
s = p.read_bytes().decode("utf-8")
crlf = "\r\n" in s
s = s.replace("\r\n", "\n")
s = re.sub(r"/\* layout probe:.*?/\* end of the layout probe \*/\n", "", s, flags=re.S)
anchor = '#include "microgoose.h"\n'
assert s.count(anchor) == 1
if n:
    pad = ("/* layout probe: unused code that moves what the linker places after it */\n"
           "__attribute__((used, noinline)) void mg_layout_pad_compat(void) {\n"
           f"    __asm__ volatile(\".rept {n}\\n\\tnop\\n\\t.endr\");\n"
           "}\n/* end of the layout probe */\n")
    s = s.replace(anchor, anchor + pad)
if crlf:
    s = s.replace("\n", "\r\n")
p.write_bytes(s.encode("utf-8"))
print(f"mg_compat.c: pad {n}")
