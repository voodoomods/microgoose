"""Functions whose size or address differs between two ELFs (nm output)."""
import subprocess, sys
nm, a, b = sys.argv[1:4]
def syms(p):
    out = subprocess.run([nm, '-S', '--defined-only', p], capture_output=True, text=True).stdout
    d = {}
    for l in out.splitlines():
        f = l.split()
        if len(f) == 4 and f[2].lower() in 'tw':
            d[f[3]] = (int(f[0], 16), int(f[1], 16))
    return d
A, B = syms(a), syms(b)
size = [(k, A[k][1], B[k][1]) for k in A if k in B and A[k][1] != B[k][1]]
moved = [(k, A[k][0], B[k][0]) for k in A if k in B and A[k][0] != B[k][0]]
print('functions:', len(A), len(B), 'only in a:', sorted(set(A) - set(B))[:10], 'only in b:', sorted(set(B) - set(A))[:10])
print('size changed:', size)
print('moved:', len(moved), 'of', len(set(A) & set(B)))
shifts = {}
for k, x, y in moved:
    shifts.setdefault(y - x, []).append(k)
for s, ks in sorted(shifts.items(), key=lambda t: -len(t[1]))[:8]:
    print(f'  shift {s:+d}: {len(ks)} e.g. {sorted(ks)[:6]}')
