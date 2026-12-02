// EXPERIMENT ONLY. hand_trace.goose with 30 busy rounds, no idle ones, and
// each late wake's timestamp. What each hand-over try did, on a build of the port
// that logs them (vary_trace.py). As timer_wake.goose's `busy` run: a
// worker spins, started 20 ms before a 1 ms timer whose ticks the program
// waits for. ROUNDS rounds; each prints how many wakes were late, every
// late wake (its tick's number, how late, the core the worker was last on)
// and every record the port made (`@h`: us since the run's first tick,
// the wake's age, what, us spent, the back-off after it).
//   microgoose run hand_trace_busy.goose --target esp32 --include hand_trace.h --seconds 90
import mcu;

extern fn ht_mark();
extern fn ht_gone();
extern fn ht_wcore() -> i32;
extern fn ht_mcore() -> i32;
extern fn ht_n() -> i32;
extern fn ht_at(i: i32, f: i32) -> i64;

struct Stop { why: i32 }
struct Spun { n: i64 }

let WARM = 10;
let TICKS = 1000;
let ROUNDS = 30;

var TOOK: i32[1010] = [0; 1010];
var WCORE: i8[1010] = [0; 1010];
var AT: i64[1010] = [0; 1010];

thread_fn spinner() {
    var n = 0;
    loop {
        n++;
        if n % 256 == 0 { ht_mark(); }
        if n % 4096 == 0 {
            let s, ok = qpoll<Stop>();
            if ok { break; }
        }
    }
    ht_gone();
    qput(Spun { n });
}

fn run(r: i64, mode: u8[:], busy: bool) {
    var s: i64 = -1;
    if busy { s = thread_spawn(spinner); delay_ms(20); }
    let h0 = ht_n();
    let id = timer_every(1000);
    var first: i64 = 0;
    var bad = 0;
    for i in WARM + TICKS {
        let src = event_wait(100);
        let now = micros();
        if src != id { bad++; continue; }
        let at = event_us();
        if i == 0 { first = at; }
        TOOK[i] = (now - at) as i32;
        AT[i] = at;
        WCORE[i] = ht_wcore() as i8;
    }
    timer_stop(id);
    let h1 = ht_n();
    if busy {
        qput(Stop { why: 0 });
        qget<Spun>();
        thread_wait(s);
    }
    var late = 0;
    var on1 = 0;
    let mc = ht_mcore() as i8;
    for i in WARM + TICKS {
        if TOOK[i] > 30 { late++; }
        if WCORE[i] == mc { on1++; }
    }
    print("@r round ", r, " ", mode, " late ", late, " worker_on_main_core ", on1, " records ", h1 - h0, " other ", bad);
    var shown = 0;
    for i in WARM + TICKS {
        if TOOK[i] > 30 && shown < 40 {
            print("@l round ", r, " tick ", i, " us ", TOOK[i], " wcore ", WCORE[i], " stamp_us ", AT[i]);
            shown++;
        }
    }
    var k = h0;
    while k < h1 && k < h0 + 60 {
        print("@h round ", r, " at_us ", ht_at(k, 0) - first, " age ", ht_at(k, 1), " what ", ht_at(k, 2),
              " spin ", ht_at(k, 3), " again_us ", ht_at(k, 4));
        k++;
    }
}

fn main() {
    delay_ms(500);
    print("@meta probe hand_trace cpu_mhz ", cpu_mhz(), " main_core ", ht_mcore());
    for r in ROUNDS {
        run(r, "busy", true);
    }
    print("@done");
}
