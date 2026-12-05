"""Trial on main: the placement rule, plus 2,048 + 100 bytes of internal RAM
held from the first spawn on (the reaper's stack and control block, without
the reaper)."""
import sys
from pathlib import Path

f = Path(sys.argv[1]) / "components/microgoose/mg_compat.c"
s = f.read_text(encoding="utf-8")
edits = [
    ("""    if (plain) {
        if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)
            >= mg_block_size(want) + mg_internal_keep())
            return mg_block(want, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);""",
     """    if (plain) {
        size_t need = mg_block_size(want) + mg_internal_keep();
        if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >= need &&
            (!mg_has_psram() ||
             heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >= need))
            return mg_block(want, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);"""),
    ("""int __wrap_pthread_create(pthread_t *t, const pthread_attr_t *attr, void *(*fn)(void *), void *arg) {
""",
     """int __wrap_pthread_create(pthread_t *t, const pthread_attr_t *attr, void *(*fn)(void *), void *arg) {
    static void *foot_stack, *foot_tcb;
    if (!foot_stack) {
        foot_stack = heap_caps_malloc(2048, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        foot_tcb = heap_caps_malloc(100, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
"""),
]
for a, b in edits:
    assert s.count(a) == 1, a[:60]
    s = s.replace(a, b)
f.write_text(s, encoding="utf-8", newline="\n")
print("main + rule + footprint")
