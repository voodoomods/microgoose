import sys
from pathlib import Path
f = Path(sys.argv[1]) / "components/microgoose/mg_compat.c"
s = f.read_text(encoding="utf-8")
for a, b in [("#define MGX_MAX 200", "#define MGX_MAX 600"),
             ("    if (b.size >= 1024 && s_mgx_nblk < MGX_MAX)", "    if (s_mgx_nblk < MGX_MAX)")]:
    assert s.count(a) == 1, a
    s = s.replace(a, b)
f.write_text(s, encoding="utf-8", newline="\n")
print("every block")
