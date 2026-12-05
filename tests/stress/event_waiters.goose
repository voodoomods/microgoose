// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//
// Whether every event reaches exactly one waiter. On the ESP32s an event
// that finds a task asleep in event_wait is handed to that task, the first
// to fall asleep, and only an event that finds none is queued
// (docs/benchmarks/optimizations.md, section 13). A pin puts out a 997 Hz
// wave and watches its own rising edges for ROUND_MS; then the wave stops,
// the waiters stop, what is left is taken with event_wait(0), and the
// events the waiters got are counted against the edges the pin took
// (pin_count), queued or not. The rounds:
//   one_1ms:   main waits, 1 ms at a time: close to the edges' period, so a
//              timeout and an edge often come together
//   one_100ms: main waits, 100 ms at a time
//   poll:      main calls event_wait(0) in a loop, which never sleeps
//   two:       main and a worker wait, 1 ms at a time
//   three:     main and two workers
//   workers:   two workers wait; main sleeps
//   five:      main and four workers: one more than the ESP32s' waiters
//              (EV_WAITERS), so one looks again at each tick
// Each `@p` line is a round: the edges counted, the events got (by main,
// by the workers, and left over), and how many were dropped.
// `@pass` if every round got every edge once and dropped none.
// From this folder:
//   microgoose run event_waiters.goose --target s3
import mcu;

struct Stop { why: i64 }
struct Got { n: i64 }

let ROUND_MS = 3000;

var PIN: i32 = 4;                      // ESP32s: GPIO4. H7: PB0
var WRONG: i64 = 0;

// Waits 1 ms at a time and counts the pin's events, until told to stop.
thread_fn waiter() {
    var n = 0;
    loop {
        let src = event_wait(1);
        if src == PIN { n++; }
        let s, ok = qpoll<Stop>();
        if ok { break; }
    }
    qput(Got { n });
}

fn round(name: u8[:], workers: i64, main_timeout: i32, main_waits: bool) {
    var ids: i64[4] = [0; 4];
    let dropped0 = event_dropped();
    pwm_start(PIN, 997);
    pwm_duty(PIN, 0.5);
    pin_watch(PIN, RISING, 0);
    for k in workers { ids[k] = thread_spawn(waiter); }
    var mine = 0;
    let end = millis() + ROUND_MS;
    while millis() < end {
        if main_waits {
            let src = event_wait(main_timeout);
            if src == PIN { mine++; }
        } else {
            delay_ms(10);
        }
    }
    pwm_stop(PIN);
    delay_ms(5);                       // the last edge's event is in by now
    for k in workers { qput(Stop { why: 0 }); }
    var theirs = 0;
    for k in workers {
        let g = qget<Got>();
        theirs += g.n;
    }
    for k in workers { thread_wait(ids[k]); }
    var left = 0;
    while event_wait(0) == PIN { left++; }
    let counted = pin_count(PIN);
    pin_watch(PIN, 0, 0);
    let dropped = event_dropped() - dropped0;
    let got = mine + theirs + left;
    if got != counted || dropped != 0 || counted < ROUND_MS / 2 { WRONG++; }
    print("@p ", name, " counted ", counted, " got ", got, " main ", mine, " workers ", theirs,
          " left ", left, " dropped ", dropped);
}

fn main() {
    if adc_bits() == 16 { PIN = 16; }
    print("@meta probe event_waiters cpu_mhz ", cpu_mhz(), " pin ", PIN);
    round("one_1ms", 0, 1, true);
    round("one_100ms", 0, 100, true);
    round("poll", 0, 0, true);
    round("two", 1, 1, true);
    round("three", 2, 1, true);
    round("workers", 2, 1, false);
    round("five", 4, 1, true);
    if WRONG == 0 { print("@pass"); }
    else { print("@fail wrong ", WRONG); }
    print("@done");
}
