"""EXPERIMENT ONLY. vary_trace3.py <worktree>

vary_trace.py for the hand-over as merged: every wake more than
EV_LATE_US old is put in a ring the probes read (hand_trace.goose,
timer_wake_trace.py). This build reads the clock at every wake to do
that; the port itself reads it only for the wakes that aren't cleared.
  what 0  cleared: the interrupt was on this core and found it free
          for the waiter, so no hand-over is tried
       1  held: the back-off's time hasn't come
       2  the other core isn't idle
       3  handed over: the other core took a task, `spin` us after `now`
       4  timed out: the other core was still idle EV_HAND_US after `now`
"""
import sys
W = sys.argv[1]
p = 'components/microgoose/mg_hal.c'
s = open(W + '/' + p, newline='').read()
crlf = '\r\n' in s
s = s.replace('\r\n', '\n')


def rep(s, a, b):
    assert s.count(a) == 1, (s.count(a), a[:60])
    return s.replace(a, b)


s = rep(s, '''static void ev_hand_over(int64_t now) {
#if portNUM_PROCESSORS > 1
    static int64_t not_before;              /* one task waits for events, as a rule */
    static uint32_t again_us;
    BaseType_t me = xPortGetCoreID();
    if (now < not_before) return;
    TaskHandle_t idle = xTaskGetIdleTaskHandleForCore(!me);
    if (xTaskGetCurrentTaskHandleForCore(!me) != idle) return;
    vPortYieldOtherCore(!me);
    while (xTaskGetCurrentTaskHandleForCore(!me) == idle) {
        if (esp_timer_get_time() - now >= EV_HAND_US) {
            again_us = again_us && now - not_before < again_us
                     ? (again_us < EV_HAND_AGAIN_MAX_US ? again_us * 2 : EV_HAND_AGAIN_MAX_US)
                     : EV_HAND_AGAIN_US;
            not_before = now + again_us;
            return;
        }
    }
    again_us = 0;
''', '''/* EXPERIMENT ONLY: the ring */
typedef struct { int64_t now; int32_t age; int16_t what; int16_t spin; uint32_t again; } mg_hand_rec_t;
mg_hand_rec_t mg_hand_log[128];
volatile uint32_t mg_hand_n;
static int32_t s_hand_age;
static void hand_log(int64_t now, int what, uint32_t again) {
    mg_hand_rec_t *r = &mg_hand_log[mg_hand_n & 127];
    r->now = now; r->age = s_hand_age; r->what = (int16_t)what;
    r->spin = (int16_t)(esp_timer_get_time() - now); r->again = again;
    mg_hand_n++;
}
static void ev_hand_over(int64_t now) {
#if portNUM_PROCESSORS > 1
    static int64_t not_before;              /* one task waits for events, as a rule */
    static uint32_t again_us;
    BaseType_t me = xPortGetCoreID();
    if (now < not_before) { hand_log(now, 1, again_us); return; }
    TaskHandle_t idle = xTaskGetIdleTaskHandleForCore(!me);
    if (xTaskGetCurrentTaskHandleForCore(!me) != idle) { hand_log(now, 2, again_us); return; }
    vPortYieldOtherCore(!me);
    while (xTaskGetCurrentTaskHandleForCore(!me) == idle) {
        if (esp_timer_get_time() - now >= EV_HAND_US) {
            again_us = again_us && now - not_before < again_us
                     ? (again_us < EV_HAND_AGAIN_MAX_US ? again_us * 2 : EV_HAND_AGAIN_MAX_US)
                     : EV_HAND_AGAIN_US;
            not_before = now + again_us;
            hand_log(now, 4, again_us);
            return;
        }
    }
    again_us = 0;
    hand_log(now, 3, again_us);
''')
s = rep(s, '''            if (waited && ev_in_the_way(s_ev_last.kept)) {
                int64_t now = esp_timer_get_time();
                if (now - s_ev_last.us > EV_LATE_US) ev_hand_over(now);
            }
''', '''            if (waited) {                 /* EXPERIMENT ONLY: the clock is read at every wake, to log the cleared ones */
                int64_t now = esp_timer_get_time();
                if (now - s_ev_last.us > EV_LATE_US) {
                    s_hand_age = (int32_t)(now - s_ev_last.us);
                    if (ev_in_the_way(s_ev_last.kept)) ev_hand_over(now);
                    else hand_log(now, 0, 0);
                }
            }
''')
if crlf:
    s = s.replace('\n', '\r\n')
open(W + '/' + p, 'w', newline='').write(s)
print('ok', W)
