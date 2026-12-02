"""EXPERIMENT ONLY. vary_guard.py <worktree> <period_us | off>

The runtime re-checks its stack canaries every 100 ms, from esp_timer's
task (mg_main.c, mg_guard). This sets that period, or leaves the timer
out, to see whether the late wakes that come 100 ms apart are its doing."""
import sys
W, V = sys.argv[1], sys.argv[2]
p = 'components/microgoose/mg_main.c'
s = open(W + '/' + p, newline='').read()
crlf = '\r\n' in s
s = s.replace('\r\n', '\n')
a = '''        esp_timer_start_periodic(t, 100 * 1000);   /* re-check canaries every 100 ms */
'''
assert s.count(a) == 1
if V == 'off':
    b = '''        (void)t;   /* EXPERIMENT ONLY: no re-check */
'''
else:
    b = '''        esp_timer_start_periodic(t, %d);   /* EXPERIMENT ONLY: was 100 * 1000 */
''' % int(V)
s = s.replace(a, b)
if crlf:
    s = s.replace('\n', '\r\n')
open(W + '/' + p, 'w', newline='').write(s)
print('ok', W, V)
