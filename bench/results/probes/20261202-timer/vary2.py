"""EXPERIMENT ONLY. vary2.py <worktree> <variant>

Variants of the port's hand-over (as merged), for
tests/stress/timer_wake.goose and pin_wake.goose:
  no-hand-over   the hardware timers alone: event_wait() doesn't look at
                 how late a wake was
  late-50        a wake counts as late past 50 us, not 30
  age-only       a late wake tries a hand-over whatever its interrupt saw
                 (the second version's rule, with the last one's back-off)
  held-5         as age-only, and a wake counts as late past 5 us, so every
                 wake does and a hand-over is tried whenever the other
                 core is idle: what the back-off is for
"""
import sys
W, V = sys.argv[1], sys.argv[2]
p = 'components/microgoose/mg_hal.c'
s = open(W + '/' + p, newline='').read()
crlf = '\r\n' in s
s = s.replace('\r\n', '\n')


def rep(a, b):
    global s
    assert s.count(a) == 1, (s.count(a), a[:60])
    s = s.replace(a, b)


KEPT = '''    return (BaseType_t)(kept >> 1) != xPortGetCoreID() || (kept & 1);
'''
AGE = '''    (void)kept;
    return 1;   /* EXPERIMENT ONLY: age alone */
'''
if V == 'no-hand-over':
    rep('''            if (waited && ev_in_the_way(s_ev_last.kept)) {
                int64_t now = esp_timer_get_time();
                if (now - s_ev_last.us > EV_LATE_US) ev_hand_over(now);
            }
''', '''            (void)waited; (void)ev_hand_over; (void)ev_in_the_way;   /* EXPERIMENT ONLY: no hand-over */
''')
elif V == 'late-50':
    rep('#define EV_LATE_US 30\n', '#define EV_LATE_US 50   /* EXPERIMENT ONLY */\n')
elif V == 'age-only':
    rep(KEPT, AGE)
elif V == 'held-5':
    rep(KEPT, AGE)
    rep('#define EV_LATE_US 30\n', '#define EV_LATE_US 5   /* EXPERIMENT ONLY */\n')
else:
    sys.exit('unknown variant ' + V)
if crlf:
    s = s.replace('\n', '\r\n')
open(W + '/' + p, 'w', newline='').write(s)
print('ok', W, V)
