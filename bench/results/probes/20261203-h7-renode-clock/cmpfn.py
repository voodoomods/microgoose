"""Compare the machine code of named functions in two ELFs.
Prints, per function, its address and size in each, and whether the bytes
are the same; when they aren't, whether the instructions are the same once
addresses are taken out of the disassembly."""
import glob
import os
import re
import subprocess
import sys

tc = glob.glob(os.path.expanduser("~/.platformio/packages/toolchain-gccarmnoneeabi*/bin"))[0]
NM, OBJDUMP = (os.path.join(tc, f"arm-none-eabi-{t}.exe") for t in ("nm", "objdump"))


def syms(elf):
    out = subprocess.run([NM, "-S", elf], capture_output=True, text=True).stdout
    d = {}
    for line in out.splitlines():
        p = line.split()
        if len(p) == 4 and p[2] in "tT":
            d[re.sub(r"\.(part|isra|constprop)\.\d+$", "", p[3])] = (int(p[0], 16) & ~1, int(p[1], 16))
    return d


def dis(elf, addr, size):
    out = subprocess.run([OBJDUMP, "-d", f"--start-address={addr:#x}", f"--stop-address={addr + size:#x}",
                          elf], capture_output=True, text=True).stdout
    raw, text = [], []
    for line in out.splitlines():
        m = re.match(r"\s*[0-9a-f]+:\s+((?:[0-9a-f]{4}\s)+)\s*(.*)", line)
        if m:
            raw.append(m.group(1).split())
            ins = re.sub(r"\s*;.*|\s*<.*?>", "", m.group(2))
            ins = re.sub(r"\b(bl?\S*|cbn?z)\s+(.*?)[0-9a-f]{6,8}$", r"\1 \2ADDR", ins)
            text.append(ins)
    return raw, text


a, b, names = sys.argv[1], sys.argv[2], sys.argv[3:]
sa, sb = syms(a), syms(b)
for n in names:
    if n not in sa or n not in sb:
        print(f"{n:22} missing in {'first' if n not in sa else 'second'}")
        continue
    (aa, az), (ba, bz) = sa[n], sb[n]
    ra, ta = dis(a, aa, az)
    rb, tb = dis(b, ba, bz)
    same = "bytes identical" if ra == rb else ("same instructions, branch offsets differ" if ta == tb
                                               else "DIFFERENT")
    print(f"{n:22} {aa:#010x}+{az:<4} {ba:#010x}+{bz:<4} moved {ba - aa:+4}  {same}")
