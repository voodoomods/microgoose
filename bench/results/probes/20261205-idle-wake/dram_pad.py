"""dram_pad.py WORKTREE N: give mg_hal.c an unused initialized array of N
bytes in internal RAM (.data), or take it away with N = 0. Nothing reads it;
it moves the static data after it and where the heap starts."""
import re
import sys
from pathlib import Path

p = Path(sys.argv[1]) / "components" / "microgoose" / "mg_hal.c"
n = int(sys.argv[2])
s = p.read_bytes().decode("utf-8")
s = re.sub(r"\r?\n/\* data layout probe:.*?/\* end of the data layout probe \*/\r?\n", "", s,
           flags=re.S)
if n:
    s += ("\n/* data layout probe: unused data that moves what follows it in RAM */\n"
          f"__attribute__((used)) uint8_t mg_layout_data[{n}] = {{1}};\n"
          "/* end of the data layout probe */\n")
p.write_bytes(s.encode("utf-8"))
print(f"mg_hal.c: data pad {n}")
