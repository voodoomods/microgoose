"""EXPERIMENT: on the ESP32s (chunks of one size), mg_qnode_free scans the
chunks oldest first with a constant size, as main does, without the hint.
    python variant_free.py <mg_qnode.c>"""
import sys

p = sys.argv[1]
s = open(p, "rb").read().decode()
nl = "\r\n" if "\r\n" in s else "\n"
old = """    uint32_t n = s_nchunks, i = s_hint;
    if (i >= n || a - s_chunk[i].lo >= s_chunk[i].size) {""".replace("\n", nl)
new = """#if MG_QNODE_FIRST == MG_QNODE_BIG
    /* EXPERIMENT: chunks of one size, scanned oldest first, as on main. */
    uint32_t n = s_nchunks, i;
    for (i = 0; i < n; i++)
        if (a - s_chunk[i].lo < MG_QNODE_FIRST) break;
    if (i >= n) {
        free(p);
        return;
    }
#else
    uint32_t n = s_nchunks, i = s_hint;
    if (i >= n || a - s_chunk[i].lo >= s_chunk[i].size) {""".replace("\n", nl)
old2 = """        s_hint = i;
    }
    blk *b = (blk *)p, *h;""".replace("\n", nl)
new2 = """        s_hint = i;
    }
#endif
    blk *b = (blk *)p, *h;""".replace("\n", nl)
assert s.count(old) == 1 and s.count(old2) == 1
s = s.replace(old, new).replace(old2, new2)
open(p, "wb").write(s.encode())
