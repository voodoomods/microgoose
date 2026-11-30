// TEMPORARY: event_wake with a trace dump at the first late wake per region.
import mcu;

extern fn timer_phase(id: i32, offset_ns: i32) -> i32;
extern fn trace_dump(region: i32) -> i32;

struct Stop { why: i64 }
struct Spun { n: i64 }

thread_fn spinner() {
    var n = 0;
    loop {
        n++;
        if n % 4096 == 0 {
            let s, ok = qpoll<Stop>();
            if ok { break; }
        }
    }
    qput(Spun { n });
}

fn sweep(region: i32, id: i32, from_ns: i64, to_ns: i64, step_ns: i64) {
    var off = from_ns;
    var late = 0;
    while off < to_ns {
        let got = timer_phase(id, off as i32);
        for i in 25 {
            let src = event_wait(100);
            let now = micros();
            if src != id { continue; }
            if i < 5 { continue; }
            let w = now - event_us();
            if w > 500 {
                late++;
                if trace_dump(region) == 1 { print("@dumped region ", region, " at_ns ", got, " event_us ", event_us(), " now ", now, " wake ", w); }
            }
        }
        off += step_ns;
    }
    print("@region ", region, " late ", late);
}

fn main() {
    let id = timer_every(1000);
    let s = thread_spawn(spinner);
    sweep(0, id, 3000, 5500, 25);
    sweep(1, id, 994000, 999000, 25);
    sweep(2, id, 992000, 994000, 25);
    qput(Stop { why: 0 });
    qget<Spun>();
    thread_wait(s);
    timer_stop(id);
    print("@done_trace");
}
