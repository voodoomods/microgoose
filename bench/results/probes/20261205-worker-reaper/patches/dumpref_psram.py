import sys
from pathlib import Path
f = Path(sys.argv[1]) / "components/microgoose/mg_compat.c"
s = f.read_text(encoding="utf-8")
a = "static mgx_blk_t s_mgx_blk[MGX_MAX];"
assert s.count(a) == 1
s = s.replace(a, "static mgx_blk_t *s_mgx_blk;")
b = "    static TaskSnapshot_t snap[32];\n"
assert s.count(b) == 1
s = s.replace(b, "    static TaskSnapshot_t *snap;\n"
                 "    if (!snap) snap = heap_caps_malloc(32 * sizeof *snap, MALLOC_CAP_SPIRAM);\n"
                 "    if (!s_mgx_blk) s_mgx_blk = heap_caps_malloc(MGX_MAX * sizeof *s_mgx_blk, MALLOC_CAP_SPIRAM);\n")
f.write_text(s, encoding="utf-8", newline="\n")
print("arrays in PSRAM")
