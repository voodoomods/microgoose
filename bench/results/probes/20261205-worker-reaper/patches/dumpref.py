"""Temporary debug patch: at every refused native stack, and when a spawn
gives up, walk the internal heap and name each block of 1 KB or more (the
dump from bench/results/dev/20261205T173202Z-...-wrover-spawn-refused's
experiment.patch). Apply in a worktree, run, then
`git checkout components/microgoose/mg_compat.c` (or restore the copy)."""
import sys
from pathlib import Path

root = Path(sys.argv[1])
f = root / "components/microgoose/mg_compat.c"
patch = (root / "bench/results/dev/20261205T173202Z-esp32-goose-e38087e-wrover-spawn-refused/experiment.patch").read_text(encoding="utf-8")
lines = patch.splitlines()
a = next(i for i, l in enumerate(lines) if l.startswith("+/* ---- EXPERIMENT"))
b = next(i for i, l in enumerate(lines) if l.startswith("+/* ---- end of EXPERIMENT"))
block = "\n".join(l[1:] for l in lines[a:b + 1]) + "\n\n"

s = f.read_text(encoding="utf-8")
decl = "int __real_pthread_create(pthread_t *t, const pthread_attr_t *attr, void *(*fn)(void *), void *arg);\n"
assert s.count(decl) == 1
s = s.replace(decl, decl + "\n" + block)

old = """    int r = __real_pthread_create(t, attr, fn, arg);
    if (MG_REFUSED(r) && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {"""
new = """    int r = __real_pthread_create(t, attr, fn, arg);
    unsigned mgx_n = ++s_mgx_spawns;
    int mgx_ref = MG_REFUSED(r);
    unsigned mgx_f0 = 0, mgx_l0 = 0, mgx_e0 = 0;
    if (mgx_ref) { mgx_f0 = heap_caps_get_free_size(MGX_CAPS); mgx_l0 = heap_caps_get_largest_free_block(MGX_CAPS); mgx_e0 = s_ended != NULL; }
    if (MG_REFUSED(r) && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {"""
assert s.count(old) == 1
s = s.replace(old, new)

old = """    if (!r && s_main_task) s_wrk_started++;"""
new = """    if (mgx_ref && r) { esp_rom_printf("@mgx at refusal %u: int_free %u int_largest %u ended %u\\n", mgx_n, mgx_f0, mgx_l0, mgx_e0); mgx_line("gave_up", mgx_n, r); mgx_dump("gave_up", mgx_n); }
    if (!r && s_main_task) s_wrk_started++;"""
assert s.count(old) == 1
s = s.replace(old, new)

f.write_text(s, encoding="utf-8", newline="\n")
print("patched", f)
