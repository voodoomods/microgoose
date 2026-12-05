"""Turn on a parked-task spawn in bench/c/bench.c (the C side of
Optimizations, section 15): run from a worktree's root; it writes the file in
place."""
from pathlib import Path

p = Path("bench/c/bench.c")
s = p.read_text(encoding="utf-8").replace("\r\n", "\n")

OLD_ENTRY = """static void thread_entry(void *p) {
    thread_t *t = p;
    t->fn(t->arg);
    xSemaphoreGive(t->done);
    vTaskSuspend(NULL);
}
"""
NEW_ENTRY = """static void thread_entry(void *p) {
    thread_t *t = p;
    for (;;) {
        t->fn(t->arg);
        xSemaphoreGive(t->done);
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);    /* parked: the next spawn wakes it */
    }
}

/* C with the pool the MicroGoose runtime has on the ESP32s (mg_compat.c):
   a joined worker's task waits for the next spawn, two at most. Only the
   suite's own task spawns and joins. */
#define BP_PARKED 2
static thread_t *s_parked[BP_PARKED];
static int s_nparked;
"""
OLD_SPAWN = """static thread_t *spawn(void (*fn)(void *), void *arg) {
    thread_t *t = pvPortMalloc(sizeof *t);
"""
NEW_SPAWN = """static thread_t *spawn(void (*fn)(void *), void *arg) {
    if (s_nparked) {
        thread_t *t = s_parked[--s_nparked];
        t->fn = fn;
        t->arg = arg;
        xTaskNotifyGive(t->task);
        return t;
    }
    thread_t *t = pvPortMalloc(sizeof *t);
"""
OLD_JOIN = """static void join(thread_t *t) {
    xSemaphoreTake(t->done, portMAX_DELAY);
    vTaskDelete(t->task);
"""
NEW_JOIN = """static void join(thread_t *t) {
    xSemaphoreTake(t->done, portMAX_DELAY);
    if (s_nparked < BP_PARKED) {
        s_parked[s_nparked++] = t;
        return;
    }
    vTaskDelete(t->task);
"""
for a, b in ((OLD_ENTRY, NEW_ENTRY), (OLD_SPAWN, NEW_SPAWN), (OLD_JOIN, NEW_JOIN)):
    assert s.count(a) == 1, a[:50]
    s = s.replace(a, b)
p.write_text(s.replace("\n", "\r\n"), encoding="utf-8", newline="")
print("parked spawn on")
