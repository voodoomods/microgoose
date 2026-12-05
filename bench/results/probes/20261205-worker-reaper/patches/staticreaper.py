"""Trial: the reaper's stack and control block in static RAM (.bss), not
taken from the heap at the first spawn, so they can't break up the internal
RAM the workers' stacks come from. Apply after lazy.py, from a worktree's
root:
    python patches/lazy.py . && python patches/staticreaper.py ."""
import sys
from pathlib import Path

f = Path(sys.argv[1]) / "components/microgoose/mg_compat.c"
s = f.read_text(encoding="utf-8")
edits = [
    ("""    TaskHandle_t h = NULL;
    int ok = xTaskCreatePinnedToCore(mg_reaper, "mg_reaper", MG_REAPER_STACK, NULL, MG_REAPER_PRIO, &h,
                                     tskNO_AFFINITY) == pdPASS;""",
     """    static StaticTask_t tcb;
    static StackType_t stack[MG_REAPER_STACK];
    TaskHandle_t h = xTaskCreateStaticPinnedToCore(mg_reaper, "mg_reaper", MG_REAPER_STACK, NULL,
                                                   MG_REAPER_PRIO, stack, &tcb, tskNO_AFFINITY);
    int ok = h != NULL;"""),
]
for a, b in edits:
    assert s.count(a) == 1, a[:60]
    s = s.replace(a, b)
f.write_text(s, encoding="utf-8", newline="\n")
print("static reaper")
