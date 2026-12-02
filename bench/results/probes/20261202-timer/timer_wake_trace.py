"""EXPERIMENT ONLY. timer_wake_trace.py <tests/stress folder> <folder to write to>

Makes timer_wake_trace.goose and timer_wake_trace.h: the timer
probe with, after each of the port's runs, every record the trace build
of the port made (vary_trace.py) and every tick that reached the program
more than 30 us after its timestamp."""
import sys
SRC, DST = sys.argv[1].rstrip('/') + '/', sys.argv[2].rstrip('/') + '/'

def rep(s, a, b, n=1):
    assert s.count(a) == n, (s.count(a), a[:70])
    return s.replace(a, b)

h = open(SRC + 'timer_wake.h', newline='').read().replace('\r\n', '\n')
h = rep(h, '''static void tw_rec_have(int64_t stamp, int32_t hw) {
''', '''/* EXPERIMENT ONLY: the trace */
typedef struct { int64_t now; int32_t age; int16_t what; int16_t spin; uint32_t again; } mg_hand_rec_t;
extern mg_hand_rec_t mg_hand_log[128];
extern volatile uint32_t mg_hand_n;
static int32_t ht_n(void) { return (int32_t)mg_hand_n; }
static int64_t ht_at(int32_t i, int32_t f) {
    const mg_hand_rec_t *r = &mg_hand_log[i & 127];
    return f == 0 ? r->now : f == 1 ? r->age : f == 2 ? r->what : f == 3 ? r->spin : (int64_t)r->again;
}
static int64_t ht_stamp[1100]; static int32_t ht_late[1100]; static int8_t ht_wc[1100]; static int ht_k;
static void ht_run0(void) { ht_k = 0; }
static int32_t ht_ticks(void) { return ht_k; }
static int64_t ht_tick(int32_t k, int32_t f) { return f == 0 ? ht_stamp[k] : f == 1 ? ht_late[k] : ht_wc[k]; }
static void tw_rec_have(int64_t stamp, int32_t hw) {
    if (ht_k < 1100) { ht_stamp[ht_k] = stamp; ht_late[ht_k] = (int32_t)(tw_have_us - stamp); ht_wc[ht_k] = tw_wcore; ht_k++; }
''')
open(DST + 'timer_wake_trace.h', 'w', newline='\n').write(h)

g = open(SRC + 'timer_wake.goose', newline='').read().replace('\r\n', '\n')
g = rep(g, '''extern fn tw_run(''', '''extern fn ht_n() -> i32;
extern fn ht_at(i: i32, f: i32) -> i64;
extern fn ht_run0();
extern fn ht_ticks() -> i32;
extern fn ht_tick(k: i32, f: i32) -> i64;
extern fn tw_run(''')
g = rep(g, '''fn port_run(on1: bool) -> bool {
''', '''var HSEEN: i32 = 0;

// EXPERIMENT ONLY: what the port's hand-over did in the run just shown.
fn hdump(round: i64, mode: u8[:]) {
    let h1 = ht_n();
    let nt = ht_ticks();
    var t0: i64 = 0;
    if nt > 0 { t0 = ht_tick(0, 0); }
    var late = 0;
    for k in nt { if ht_tick(k as i32, 1) > 30 { late++; } }
    print("@H round ", round, " ", mode, " ticks ", nt, " late ", late, " records ", h1 - HSEEN);
    var shown = 0;
    for k in nt {
        if ht_tick(k as i32, 1) > 30 && shown < 30 {
            print("@L round ", round, " ", mode, " tick ", k, " at_us ", ht_tick(k as i32, 0) - t0,
                  " late ", ht_tick(k as i32, 1), " wcore ", ht_tick(k as i32, 2));
            shown++;
        }
    }
    var k = HSEEN;
    if h1 - k > 40 { k = h1 - 40; }
    while k < h1 {
        print("@R round ", round, " ", mode, " at_us ", ht_at(k, 0) - t0, " age ", ht_at(k, 1), " what ", ht_at(k, 2),
              " spin ", ht_at(k, 3), " again_us ", ht_at(k, 4));
        k++;
    }
    HSEEN = h1;
}

fn port_run(on1: bool) -> bool {
    ht_run0();
''')
g = rep(g, '''    if port_run(false) { show(round, mode, 1, 0, busy); }
''', '''    if port_run(false) { show(round, mode, 1, 0, busy); hdump(round, mode); }
''')
g = rep(g, '''            show(round, "busy_on1", 1, 0, true);
''', '''            show(round, "busy_on1", 1, 0, true);
            hdump(round, "busy_on1");
''')
open(DST + 'timer_wake_trace.goose', 'w', newline='\n').write(g)
print('ok')
