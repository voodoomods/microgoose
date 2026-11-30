// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//
// Whether event_wait sleeps through an event that comes while it is
// getting ready to sleep, and wakes only at the next 1 ms tick. On the H7
// the main task loops at every tick (its wait times out then), so a timer
// whose interrupt comes just after the tick lands in that loop each time.
// event_wake.h puts a 1 ms timer's interrupts at a chosen offset after the
// tick; at each offset the program takes TICKS of them and counts the ones
// it got more than LATE_US after their timestamp. Two cases:
//   idle: no worker, so event_wait sleeps in WFI
//   busy: a worker spins, so event_wait blocks its task
// each swept over the whole millisecond in coarse steps, and over the
// first microseconds after the tick in fine ones. From this folder:
//   python ../../mg.py run event_wake.goose --target h7 --include event_wake.h --seconds 180
import mcu;

extern fn timer_phase(id: i32, offset_ns: i32) -> i32;

struct Stop { why: i64 }
struct Spun { n: i64 }

let PERIOD_US = 1000;
let SKIP = 5;            // ticks after each restart, not counted
let TICKS = 20;          // ticks counted at each offset
let LATE_US = 500;

// Busy until told to stop.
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

// Takes TICKS ticks of timer `id`: how many came late, the latest, and how
// many waits got something else.
fn take(id: i32) -> i64, i64, i64 {
    var late = 0;
    var worst = 0;
    var other = 0;
    for i in SKIP + TICKS {
        let src = event_wait(100);
        let now = micros();
        if src != id { other++; continue; }
        if i < SKIP { continue; }
        let w = now - event_us();
        if w > LATE_US { late++; }
        if w > worst { worst = w; }
    }
    return late, worst, other;
}

// Offsets from_ns, from_ns + step_ns, ... below to_ns: late wakes in all.
fn sweep(mode: u8[:], id: i32, from_ns: i64, to_ns: i64, step_ns: i64) -> i64 {
    var offsets = 0;
    var hit = 0;
    var late_all = 0;
    var other_all = 0;
    var worst_all = 0;
    var off = from_ns;
    while off < to_ns {
        let got = timer_phase(id, off as i32);
        if got < 0 {
            print("@event_wake no_phase_control");
            return -1;
        }
        let late, worst, other = take(id);
        if late > 0 || other > 0 {
            print("@late ", mode, " at_ns ", got, " late ", late, " of ", TICKS,
                  " worst_us ", worst, " other ", other);
            hit++;
        }
        late_all += late;
        other_all += other;
        if worst > worst_all { worst_all = worst; }
        offsets++;
        off += step_ns;
    }
    print("@sweep ", mode, " ", from_ns, "..", to_ns, " ns step ", step_ns, ": ", offsets,
          " offsets, ", hit, " with late wakes; ", late_all, " late of ", offsets * TICKS,
          ", worst ", worst_all, " us, other ", other_all);
    return late_all + other_all;
}

fn both(mode: u8[:], id: i32, fine_to_ns: i64, fine_step_ns: i64) -> i64 {
    let coarse = sweep(mode, id, 0, PERIOD_US * 1000, 2000);
    if coarse < 0 { return coarse; }
    let fine = sweep(mode, id, 0, fine_to_ns, fine_step_ns);
    if fine < 0 { return fine; }
    return coarse + fine;
}

fn main() {
    let id = timer_every(PERIOD_US);
    let idle = both("idle", id, 5000, 10);
    let s = thread_spawn(spinner);
    let busy = both("busy", id, 10000, 25);
    qput(Stop { why: 0 });
    qget<Spun>();
    thread_wait(s);
    timer_stop(id);
    print("@event_wake idle ", idle, " busy ", busy);
    if idle == 0 && busy == 0 { print("@pass"); } else { print("@FAIL"); }
}
