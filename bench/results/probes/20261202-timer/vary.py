"""EXPERIMENT ONLY. vary.py <worktree> <variant>

Variants of the port, for tests/stress/timer_wake.goose:
  isr-dispatch   on main: esp_timer may run callbacks in its interrupt
                 handler (CONFIG_ESP_TIMER_SUPPORTS_ISR_DISPATCH_METHOD), so
                 the probe's c_isr way is built
  no-hand-over   on the change: the hardware timers alone; event_wait()
                 doesn't look at how late a wake was
  late-50        on the change: a wake counts as late past 50 us, not 30
  late-5         on the change: a wake counts as late past 5 us, so every
                 wake does, and a hand-over is tried whenever the other
                 core is idle: what the back-off is for
"""
import sys
W, V = sys.argv[1], sys.argv[2]

def load(p):
    s = open(W + '/' + p, newline='').read()
    return s.replace('\r\n', '\n'), '\r\n' in s

def save(p, s, crlf):
    if crlf:
        s = s.replace('\n', '\r\n')
    open(W + '/' + p, 'w', newline='').write(s)

def rep(s, a, b):
    assert s.count(a) == 1, (s.count(a), a[:60])
    return s.replace(a, b)

if V == 'isr-dispatch':
    p = 'firmware/sdkconfig.defaults'
    s, crlf = load(p)
    if not s.endswith('\n'):
        s += '\n'
    save(p, s + 'CONFIG_ESP_TIMER_SUPPORTS_ISR_DISPATCH_METHOD=y\n', crlf)
elif V == 'no-hand-over':
    p = 'components/microgoose/mg_hal.c'
    s, crlf = load(p)
    s = rep(s, '''            if (waited) {
                int64_t now = esp_timer_get_time();
                if (now - s_ev_last.us > EV_LATE_US) ev_hand_over(now);
            }
''', '''            (void)waited; (void)ev_hand_over;   /* EXPERIMENT ONLY: no hand-over */
''')
    save(p, s, crlf)
elif V == 'late-50':
    p = 'components/microgoose/mg_hal.c'
    s, crlf = load(p)
    s = rep(s, '#define EV_LATE_US 30\n', '#define EV_LATE_US 50   /* EXPERIMENT ONLY */\n')
    save(p, s, crlf)
elif V == 'late-5':
    p = 'components/microgoose/mg_hal.c'
    s, crlf = load(p)
    s = rep(s, '#define EV_LATE_US 30\n', '#define EV_LATE_US 5   /* EXPERIMENT ONLY */\n')
    save(p, s, crlf)
else:
    sys.exit('unknown variant ' + V)
print('ok', W, V)
