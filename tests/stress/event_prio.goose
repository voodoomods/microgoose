// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//
// Does task_priority(1) bring every event to the program as it comes,
// whatever its workers are doing? A timer of 1,003 us (a period that doesn't
// divide the scheduler's 1 ms tick, so its ticks fall everywhere in it) is
// waited for with 0, 1 and 2 workers spinning, first at the priority every
// thread starts at, then one step up. Each time is from the tick's
// timestamp, taken in its interrupt, to event_wait() having returned it.
// TICKS ticks are counted after WARM.
//
// Each `@p` line is one run: the fastest wake, the median, the 99th
// percentile and the slowest in us, and how many took 100 us or more.
// `@pass` if every run got every tick, in order, none dropped, and none of
// the runs one step up had a wake of 100 us or more. At priority 0 beside
// workers the late wakes are expected: they are what the step is for.
// The emulators' clocks are too coarse for this: run it on a board.
// From this folder:
//   microgoose run event_prio.goose --target s3
import mcu;

struct Stop { why: i64 }
struct Spun { n: i64 }

let WARM = 10;
let TICKS = 1000;

var WRONG: i64 = 0;
var TOOK: i64[TICKS] = [0; TICKS];
var IDS: i64[2] = [0; 2];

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

fn sort(n: i64) {
    for i in 1..n {
        let v = TOOK[i];
        var j = i - 1;
        while j >= 0 && TOOK[j] > v { TOOK[j + 1] = TOOK[j]; j--; }
        TOOK[j + 1] = v;
    }
}

fn run(up: i32, busy: i64) {
    let got = task_priority(up);
    for k in busy { IDS[k] = thread_spawn(spinner); }
    if busy > 0 { delay_ms(20); }
    let id = timer_every(1003);
    var n = 0;
    var seen = 0;
    var last: i64 = 0;
    var bad = 0;
    while seen < WARM + TICKS {
        let src = event_wait(100);
        let now = micros();
        if src != id {
            bad++;
            if src < 0 { break; }
            continue;
        }
        let at = event_us();
        if at < last || at > now { bad++; }
        if seen >= WARM {
            TOOK[n] = now - at;
            n++;
        }
        last = at;
        seen++;
    }
    timer_stop(id);
    for k in busy { qput(Stop { why: 0 }); }
    for k in busy { qget<Spun>(); }
    for k in busy { thread_wait(IDS[k]); }
    task_priority(0);
    var over = 0;
    for i in n { if TOOK[i] >= 100 { over++; } }
    sort(n);
    if n != TICKS || bad > 0 || event_dropped() > 0 || got != up { WRONG++; }
    if up > 0 && over > 0 { WRONG++; }
    if n > 0 {
        print("@p up ", up, " busy ", busy, " n ", n, " us ", TOOK[0], " ", TOOK[n / 2], " ",
              TOOK[n * 99 / 100], " ", TOOK[n - 1], " over100 ", over,
              " other ", bad, " dropped ", event_dropped());
    } else {
        print("@p up ", up, " busy ", busy, " n 0 other ", bad);
    }
}

fn main() {
    print("@meta probe event_prio cpu_mhz ", cpu_mhz(), " cores ", hardware_threads());
    for up in 2 {
        for busy in 3 { run(up as i32, busy); }
    }
    if WRONG == 0 { print("@pass"); }
    else { print("@fail wrong ", WRONG); }
    print("@done");
}
