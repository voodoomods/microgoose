"""Temporary debug patch: where each worker's data stack goes, and what the
internal RAM looks like at a refused native stack. Apply in a worktree,
run, then `git checkout components/microgoose/mg_compat.c`."""
import sys
from pathlib import Path

f = Path(sys.argv[1]) / "components/microgoose/mg_compat.c"
s = f.read_text(encoding="utf-8")

STAT = ('(unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT), '
        '(unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)')

old = """    uint8_t *p = mg_alloc_internal(want, plain);
    if (p) return p;
#if CONFIG_SPIRAM
    p = plain ? mg_block(want, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
              : heap_caps_aligned_alloc(MG_GUARD_BYTES, want, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p) return p;
#endif"""
new = """    uint8_t *p = mg_alloc_internal(want, plain);
    if (p) { if (plain) esp_rom_printf("@dbg ds int free %u largest %u\\n", %s); return p; }
#if CONFIG_SPIRAM
    p = plain ? mg_block(want, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
              : heap_caps_aligned_alloc(MG_GUARD_BYTES, want, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p) { if (plain) esp_rom_printf("@dbg ds psram free %u largest %u\\n", %s); return p; }
#endif""".replace("%s", STAT)
assert s.count(old) == 1
s = s.replace(old, new)

old = """    if (MG_REFUSED(r) && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
        s_stack_waits++;"""
new = """    if (MG_REFUSED(r) && xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
        esp_rom_printf("@dbg native refused free %u largest %u ended %d\\n", %s, s_ended != NULL);
        s_stack_waits++;""".replace("%s", STAT)
assert s.count(old) == 1
s = s.replace(old, new)

old = """    int r = __real_pthread_create(t, attr, fn, arg);
    if (MG_REFUSED(r)"""
new = """    int r = __real_pthread_create(t, attr, fn, arg);
    if (!r) esp_rom_printf("@dbg native ok free %u largest %u\\n", %s);
    if (MG_REFUSED(r)""".replace("%s", STAT)
assert s.count(old) == 1
s = s.replace(old, new)

f.write_text(s, encoding="utf-8", newline="\n")
print("patched", f)
