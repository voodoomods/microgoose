"""layout_pad.py WORKTREE N: give mg_hal.c an unused function of N nops (or
take it away with N = 0). It runs nowhere; it only moves the code the linker
places after it, to see how much a benchmark moves with layout alone."""
import re
import sys
from pathlib import Path

p = Path(sys.argv[1]) / "components" / "microgoose" / "mg_hal.c"
n = int(sys.argv[2])
s = p.read_bytes().decode("utf-8")
s = re.sub(r"\r?\n/\* layout probe:.*?/\* end of the layout probe \*/\r?\n", "", s, flags=re.S)
if n:
    s += ("\n/* layout probe: unused code that moves what the linker places after it */\n"
          "__attribute__((used, noinline)) void mg_layout_pad(void) {\n"
          f"    __asm__ volatile(\".rept {n}\\n\\tnop\\n\\t.endr\");\n"
          "}\n/* end of the layout probe */\n")
p.write_bytes(s.encode("utf-8"))
print(f"mg_hal.c: pad {n}")
