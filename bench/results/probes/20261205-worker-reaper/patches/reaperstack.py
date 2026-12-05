"""Debug patch: the reaper's stack size from the argument, and the least
stack it ever had left printed on the program's last line, with how many
threads it joined. Apply in a worktree:
    python reaperstack.py <worktree> <bytes>
then `git checkout components/microgoose` to take it out."""
import sys
from pathlib import Path

root, size = Path(sys.argv[1]), int(sys.argv[2])
trace = len(sys.argv) > 3 and sys.argv[3] == "trace"
c = root / "components/microgoose/mg_compat.c"
s = c.read_text(encoding="utf-8")
s = s.replace("#define MG_REAPER_STACK 2048", f"#define TRACE {int(trace)}\n#define MG_REAPER_STACK 2048", 1)
edits = [
    ("#define MG_REAPER_STACK 2048", f"#define MG_REAPER_STACK {size}"),
    ("static unsigned mg_reap(int *on_core) {",
     """static volatile unsigned s_dbg_hwm = 0xffffffff, s_dbg_joined;
static unsigned mg_reap(int *on_core) {"""),
    ("""static void mg_reaper(void *arg) {
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);""",
     """unsigned mg_dbg_reaper_hwm(void) { return s_dbg_hwm; }
unsigned mg_dbg_reaper_joined(void) { return s_dbg_joined; }
static void mg_reaper(void *arg) {
    (void)arg;
    for (;;) {
        unsigned h = (unsigned)uxTaskGetStackHighWaterMark(NULL);
        if (h < s_dbg_hwm) {
            s_dbg_hwm = h;
            if (TRACE) esp_rom_printf("[dbg] reaper least left %u after %u joins\\n", h, s_dbg_joined);
        }
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);"""),
    ("""    s_reaper = h;
    s_reaper_state = ok ? 2 : -1;""",
     """    s_reaper = h;
    s_reaper_state = ok ? 2 : -1;
    if (TRACE && ok) {
        extern int _bss_end, _heap_start;
        esp_rom_printf("[dbg] reaper stack %p..%p tcb %p, bss_end %p heap_start %p\\n",
                       pxTaskGetStackStart(h), pxTaskGetStackStart(h) + MG_REAPER_STACK, (void *)h,
                       (void *)&_bss_end, (void *)&_heap_start);
    }"""),
    ("""            pthread_join(w->self, NULL);
            free(w);
            n++;""",
     """            pthread_join(w->self, NULL);
            free(w);
            n++;
            s_dbg_joined++;"""),
]
for a, b in edits:
    assert s.count(a) == 1, a[:60]
    s = s.replace(a, b)
c.write_text(s, encoding="utf-8", newline="\n")

m = root / "components/microgoose/mg_main.c"
s = m.read_text(encoding="utf-8")
a = """    printf(")\\n");
    fflush(stdout);
}"""
b = """    printf(")\\n");
    {
        extern unsigned mg_dbg_reaper_hwm(void), mg_dbg_reaper_joined(void);
        printf("[dbg] reaper stack %u, least left %u, joined %u\\n", (unsigned)SIZE,
               mg_dbg_reaper_hwm(), mg_dbg_reaper_joined());
    }
    fflush(stdout);
}""".replace("SIZE", str(size))
assert s.count(a) == 1, "mg_main exit"
s = s.replace(a, b)
m.write_text(s, encoding="utf-8", newline="\n")
print(f"reaper stack {size}, high-water mark printed at exit")
