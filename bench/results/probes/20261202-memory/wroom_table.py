"""wroom_table.py <c> <before> <before timers> <before faults> <after>
<after timers> <after faults> <after 4k>: the WROOM's table for section 9
from summary.json files (run folders, full paths)."""
import json
import sys

sys.stdout.reconfigure(encoding="utf-8")
sys.stderr.reconfigure(encoding="utf-8")
names = ["c", "b", "bt", "bf", "a", "at", "af", "k"]
S = {n: json.load(open(p + "/summary.json")) for n, p in zip(names, sys.argv[1:9])}
ORDER = ['clock_1000', 'crc32', 'heapsort', 'mandel_f64', 'mandel_f32', 'matmul_f32', 'queue_2000',
         'pingpong', 'spawn_wait', 'scale_1w', 'scale_2w', 'scale_4w', 'scale_main', 'timer_idle_gap',
         'timer_idle_wake', 'timer_busy_gap', 'timer_busy_wake', 'fault_contained']


def med(s, k):
    v = S[s].get(k)
    if isinstance(v, dict) and v.get('all', {}).get('n'):
        return v['all']['median']


def f(x):
    if x is None:
        return 'stopped'
    if abs(x) < 1000:
        return '%d' % x if x == int(x) else '%.1f' % x
    return '{:,.0f}'.format(x) if x == int(x) else '{:,.1f}'.format(x)


print('| WROOM, medians (µs) | before | after, as built | after, `--worker-reserve 4K` | 4K ÷ before | 4K ÷ `c` |')
print('|---|---|---|---|---|---|')
for k in ORDER:
    b, a, dag = med('b', k), med('a', k), ''
    if b is None and k.startswith('timer'):
        b, a, dag = med('bt', k), med('at', k), ' †'
    if b is None and k.startswith('fault'):
        b, a, dag = med('bf', k), med('af', k), ' †'
    kk, c = med('k', k), med('c', k)
    r1 = '%.3f' % (kk / b) if b and kk is not None else '—'
    r2 = '%.2f' % (kk / c) if c and kk is not None else '—'
    print('| `%s` | %s%s | %s%s | %s | %s | %s |' % (k, f(b), dag if b is not None else '',
                                               f(a), dag if a is not None else '', f(kk), r1, r2))
    for s in ('b', 'bt', 'bf', 'a', 'at', 'af', 'k'):
        v = S[s].get(k)
        if isinstance(v, dict) and v.get('boot_medians'):
            print('   ', k, s, v['boot_medians'], {x: v['all'][x] for x in ('n', 'min', 'p99', 'max')},
                  file=sys.stderr)
