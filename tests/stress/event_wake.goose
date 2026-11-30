// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//
// Whether event_wait sleeps through an event that comes while it is
// getting ready to sleep, and wakes only at the next 1 ms tick. On the H7
// the waiting task goes round its loop at every tick (its wait times out
// then), so a timer whose interrupts come just after the tick lands in
// that loop each time. event_wake.h puts a 1 ms timer's interrupts at a
// chosen offset after the tick; at each offset the program takes TICKS of
// them and counts the ones it got more than LATE_US after their timestamp.
// Three cases:
//   idle:  no worker, so event_wait sleeps in WFI
//   busy:  a worker spins, so event_wait blocks its task
//   busy2: two workers spin, so the task shares the CPU with two others
// each swept over the whole millisecond in coarse steps, and over the
// first microseconds after the tick in fine ones; busy and busy2 also over
// the last microseconds before the tick.
//
// Late wakes are counted by where their offset falls. Within NEAR_NS after
// the tick is the gap this probe is for: there should be none. Within
// NEAR_NS before it, with a busy worker, the task that got the event can
// lose the CPU to a worker at the tick for a whole 1 ms time slice (two,
// with two workers): that is reported (@slice), and doesn't fail the probe.
// Anywhere else, none.
// From this folder:
//   python ../../mg.py run event_wake.goose --target h7 --include event_wake.h --seconds 240
import mcu;

extern fn timer_phase(id: i32, offset_ns: i32) -> i32;

struct Stop { why: i64 }
struct Spun { n: i64 }

let PERIOD_US = 1000;
let PERIOD_NS = 1000000;
let SKIP = 5;            // ticks after each restart, not counted
let TICKS = 20;          // ticks counted at each offset
let LATE_US = 500;
let NEAR_NS = 20000;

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

// Offsets from_ns, from_ns + step_ns, ... below to_ns. Returns the late
// wakes just after the tick, just before it, and elsewhere (with the waits
// that got something else), or -1 for no phase control.
fn sweep(mode: u8[:], id: i32, from_ns: i64, to_ns: i64, step_ns: i64) -> i64, i64, i64 {
    var offsets = 0;
    var hit = 0;
    var after = 0;
    var before = 0;
    var elsewhere = 0;
    var worst_all = 0;
    var off = from_ns;
    while off < to_ns {
        let got = timer_phase(id, off as i32);
        if got < 0 {
            print("@event_wake no_phase_control");
            return -1, -1, -1;
        }
        let late, worst, other = take(id);
        if late > 0 || other > 0 {
            print("@late ", mode, " at_ns ", got, " late ", late, " of ", TICKS,
                  " worst_us ", worst, " other ", other);
            hit++;
        }
        if got < NEAR_NS { after += late; }
        else if got >= PERIOD_NS - NEAR_NS { before += late; }
        else { elsewhere += late; }
        elsewhere += other;
        if worst > worst_all { worst_all = worst; }
        offsets++;
        off += step_ns;
    }
    print("@sweep ", mode, " ", from_ns, "..", to_ns, " ns step ", step_ns, ": ", offsets,
          " offsets, ", hit, " with late wakes; late ", after, " after the tick, ", before,
          " before it, ", elsewhere, " elsewhere, of ", offsets * TICKS, "; worst ", worst_all, " us");
    return after, before, elsewhere;
}

fn main() {
    let id = timer_every(PERIOD_US);
    var after = 0;
    var before = 0;
    var elsewhere = 0;
    var slice = 0;
    // idle: the whole millisecond, then the first 5 us after the tick
    let a1, b1, e1 = sweep("idle", id, 0, PERIOD_NS, 2000);
    let a2, b2, e2 = sweep("idle", id, 0, 5000, 10);
    if a1 < 0 || a2 < 0 { print("@FAIL"); return; }
    after += a1 + a2;
    before += b1 + b2;
    elsewhere += e1 + e2;
    // busy: the same, the first 10 us, and the last 10 us before the tick
    let s = thread_spawn(spinner);
    let a3, b3, e3 = sweep("busy", id, 0, PERIOD_NS, 2000);
    let a4, b4, e4 = sweep("busy", id, 0, 10000, 25);
    let a5, b5, e5 = sweep("busy", id, PERIOD_NS - 10000, PERIOD_NS, 25);
    // busy2: the same with a second worker
    let s2 = thread_spawn(spinner);
    let a6, b6, e6 = sweep("busy2", id, 0, PERIOD_NS, 2000);
    let a7, b7, e7 = sweep("busy2", id, 0, 10000, 25);
    let a8, b8, e8 = sweep("busy2", id, PERIOD_NS - 10000, PERIOD_NS, 25);
    qput(Stop { why: 0 });
    qput(Stop { why: 0 });
    qget<Spun>();
    qget<Spun>();
    thread_wait(s);
    thread_wait(s2);
    timer_stop(id);
    after += a3 + a4 + a5 + a6 + a7 + a8;
    slice = b3 + b4 + b5 + b6 + b7 + b8;
    elsewhere += e3 + e4 + e5 + e6 + e7 + e8;
    print("@event_wake after_tick ", after, " idle_before_tick ", before, " elsewhere ", elsewhere);
    print("@slice busy_before_tick ", slice);
    if after == 0 && before == 0 && elsewhere == 0 { print("@pass"); } else { print("@FAIL"); }
}
