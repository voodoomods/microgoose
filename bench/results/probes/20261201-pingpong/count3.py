# count3.py <mg_sync.c>: EXPERIMENT counters in mg_sync (ESP-IDF only), for
# main's version and the change's: [0] lock_slow calls, [1] sleeps on a
# mutex, [2] condition waits, [3] gives, [4] gives for a mutex, [5] spins
# for the critical section (the change's only), [6] cycles asleep, [7] sleeps.
import sys
p = sys.argv[1]
s = open(p, 'rb').read().decode()
nl = '\r\n' if '\r\n' in s else '\n'
s = s.replace('\r\n', '\n')
def rep(a, b, need=1):
    global s
    assert s.count(a) == need, (a, s.count(a))
    s = s.replace(a, b)
rep('#define UNSET 0xFFFFFFFFu', 'volatile uint32_t mg_sync_dbg[8];   /* EXPERIMENT ONLY */\n#define UNSET 0xFFFFFFFFu')
rep('    if (cas(s, UNSET, 1)) return 0;               /* a static one\'s first use */\n',
    '    if (cas(s, UNSET, 1)) return 0;               /* a static one\'s first use */\n    mg_sync_dbg[0]++;\n')
rep('        join(&w);\n        EXIT();\n        sleep_on(&w, 0);', '        join(&w);\n        EXIT();\n        mg_sync_dbg[1]++;\n        sleep_on(&w, 0);')
rep('    mg_waiter w = { .on = n, .cond = 1', '    mg_sync_dbg[2]++;\n    mg_waiter w = { .on = n, .cond = 1')
if '        xTaskNotifyGive(w->task);\n' in s and 'w_give(w);' not in s:
    rep('        xTaskNotifyGive(w->task);\n', '        mg_sync_dbg[3]++; if (!w->cond) mg_sync_dbg[4]++;\n        xTaskNotifyGive(w->task);\n')
    rep('        uint32_t got = ticks ? ulTaskNotifyTake(pdFALSE, ticks) : 0;\n',
        '        uint32_t c0 = esp_cpu_get_cycle_count();\n        uint32_t got = ticks ? ulTaskNotifyTake(pdFALSE, ticks) : 0;\n        mg_sync_dbg[6] += esp_cpu_get_cycle_count() - c0; mg_sync_dbg[7]++;\n')
else:
    rep('        w_give(w);\n', '        mg_sync_dbg[3]++; if (!w->cond) mg_sync_dbg[4]++;\n        w_give(w);\n')
    rep('        int got = ticks ? w_take(w, ticks) : 0;\n',
        '        uint32_t c0 = esp_cpu_get_cycle_count();\n        int got = ticks ? w_take(w, ticks) : 0;\n        mg_sync_dbg[6] += esp_cpu_get_cycle_count() - c0; mg_sync_dbg[7]++;\n')
    rep('static volatile uint32_t s_lock;', 'extern volatile uint32_t mg_sync_dbg[8];   /* EXPERIMENT ONLY */' + chr(10) + 'static volatile uint32_t s_lock;')
    rep('    while (!xt_utils_compare_and_set(&s_lock, 0, 1)) {}', '    while (!xt_utils_compare_and_set(&s_lock, 0, 1)) { mg_sync_dbg[5]++; }')
open(p, 'wb').write(s.replace('\n', nl).encode())
print('counters added to', p)
