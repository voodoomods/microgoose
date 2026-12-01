"""Compare the machine code of a range of app.c lines in two ELFs: the
instructions objdump -l attributes to them, with addresses taken out."""
import re, subprocess, sys
od, fn = sys.argv[1], sys.argv[2]
def code(elf, lo, hi, shift):
    out = subprocess.run([od, '-d', '-l', '--no-show-raw-insn', f'--disassemble={fn}', elf],
                         capture_output=True, text=True).stdout
    line, got, first = None, [], None
    for l in out.splitlines():
        m = re.search(r'app\.c:(\d+)', l)
        if m:
            line = int(m.group(1)) - shift
            continue
        m = re.match(r'\s*([0-9a-f]+):\s+(.*)', l)
        if m and line is not None and lo <= line <= hi:
            a = int(m.group(1), 16)
            first = a if first is None else first
            ins = re.sub(r'\b[0-9a-f]{8}\b', 'ADDR', m.group(2))
            ins = re.sub(r'<[^>]*>', '', ins).split(';')[0].strip()
            got.append((line, ins))
    return got, first
for spec in sys.argv[5:]:
    name, lo, hi = spec.split(':'); lo, hi = int(lo), int(hi)
    a, fa = code(sys.argv[3], lo, hi, 0)
    b, fb = code(sys.argv[4], lo, hi, 1)
    same = a == b
    print(f'{name}: {len(a)} vs {len(b)} instructions, identical: {same}, '
          f'first at {fa:#x} / {fb:#x} (moved {fb - fa:+d}, mod 32: {fa % 32} / {fb % 32})' if fa and fb else f'{name}: {len(a)} {len(b)}')
    if not same:
        import difflib
        for d in list(difflib.unified_diff([f'{x} {y}' for x, y in a], [f'{x} {y}' for x, y in b], lineterm='', n=0))[:12]:
            print('   ', d)
