"""place_check.py A B: of the functions in flash after mg_qnode_free
in B, how many sit at the same address in A (`nm -n -S` output, the nm-*.txt files here)."""
import sys


def funcs(path):
    out = {}
    for line in open(path, encoding="utf-8", errors="replace"):
        f = line.split()
        if len(f) == 4 and f[2] in "tT":
            out.setdefault(f[3], int(f[0], 16))
    return out


a, b = funcs(sys.argv[1]), funcs(sys.argv[2])
q = b["mg_qnode_free"]
after = [n for n, ad in b.items() if ad > q and ad >= 0x42000000 and ad < 0x44000000]
same = [n for n in after if a.get(n) == b[n]]
qa = funcs(sys.argv[1])["mg_qnode_free"]
print(f"mg_qnode_free at {qa:#x} and {q:#x}; after it in B: {len(after)} functions, "
      f"{len(same)} at the same address in A")
