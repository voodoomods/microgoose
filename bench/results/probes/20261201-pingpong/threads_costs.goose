// EXPERIMENT ONLY: the suite's queue_2000 and spawn_wait (bench/goose/bench.goose),
// with mg_sync's counters (count3.py) per section: per run of queue_2000 and
// per spawn and wait.
import mcu;
extern fn tc_dbg(i: i64) -> i64;
extern fn tc_reset();

struct Ready { core: i32 }
struct Go { n: i64 }
struct Msg { seq: i64, v: i64 }

let WARMUP = 5;
let REPS = 15;
let QUEUE_MSGS = 2000;
let SPAWN_N = 50;

thread_fn producer() {
    qput(Ready { core: core_id() });
    let g = qget<Go>();
    for i in g.n { qput(Msg { seq: i, v: i * 3 }); }
}

thread_fn noop() {}

fn counters(name: u8[:], round: i64, n: i64) {
    print("@dbg ", name, " round ", round, " per ", n, " lock_slow ", tc_dbg(0), " lock_sleeps ", tc_dbg(1),
          " cond_waits ", tc_dbg(2), " gives ", tc_dbg(3), " mutex_gives ", tc_dbg(4),
          " enter_spins ", tc_dbg(5), " sleep_cycles ", tc_dbg(6), " sleeps ", tc_dbg(7));
}

fn main() {
    var sum = 0;
    for round in 3 {
        // queue_2000
        var lo = 1000000000;
        var hi = 0;
        var tot = 0;
        for r in WARMUP + REPS {
            if r == WARMUP { tc_reset(); }
            let id = thread_spawn(producer);
            qget<Ready>();
            let t0 = micros();
            qput(Go { n: QUEUE_MSGS });
            for i in QUEUE_MSGS { sum += qget<Msg>().v; }
            let dt = micros() - t0;
            thread_wait(id);
            if r >= WARMUP { tot += dt; if dt < lo { lo = dt; } if dt > hi { hi = dt; } }
        }
        print("@q queue_2000 round ", round, " min ", lo, " mean ", tot / REPS, " max ", hi);
        counters("queue_2000", round, REPS);
        // spawn_wait
        lo = 1000000000; hi = 0; tot = 0;
        for r in WARMUP + SPAWN_N {
            if r == WARMUP { tc_reset(); }
            let t0 = micros();
            thread_wait(thread_spawn(noop));
            let dt = micros() - t0;
            if r >= WARMUP { tot += dt; if dt < lo { lo = dt; } if dt > hi { hi = dt; } }
        }
        print("@q spawn_wait round ", round, " min ", lo, " mean ", tot / SPAWN_N, " max ", hi);
        counters("spawn_wait", round, SPAWN_N);
    }
    print("@check ", sum);
}
