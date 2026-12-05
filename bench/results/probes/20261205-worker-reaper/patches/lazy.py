"""Trial: the reaper just above the idle tasks, joining when a core has
nothing else to do; allocations that find no room still join at once."""
import sys
from pathlib import Path

f = Path(sys.argv[1]) / "components/microgoose/mg_compat.c"
s = f.read_text(encoding="utf-8")
edits = [
    ("#define MG_REAPER_PRIO (CONFIG_PTHREAD_TASK_PRIO_DEFAULT + 4)",
     "#define MG_REAPER_PRIO (tskIDLE_PRIORITY + 1)"),
    ("""    /* At the reaper's priority, waking it doesn't take this core from this
       worker: it runs on the other one, while this one goes on to stop. */
    vTaskPrioritySet(NULL, MG_REAPER_PRIO);
""", ""),
    ("""        unsigned spun = 0;
        for (;;) {
            int on_core = 0;
            mg_reap(&on_core);
            if (!s_ended) break;
            /* One still ending on the other core takes microseconds; one held
               off by a task above it, or by this one on this core, gets a tick. */
            if (on_core && spun++ < MG_REAPER_SPIN_US) {
                esp_rom_delay_us(1);
            } else {
                vTaskDelay(1);
                spun = 0;
            }
        }""",
     """        for (;;) {
            mg_reap(NULL);
            if (!s_ended) break;
            vTaskDelay(1);
        }"""),
]
for a, b in edits:
    assert s.count(a) == 1, a[:60]
    s = s.replace(a, b)
f.write_text(s, encoding="utf-8", newline="\n")
print("lazy reaper")
