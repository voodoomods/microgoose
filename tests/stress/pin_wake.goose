// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//
// How long a pin's edge takes to reach a program that waits for it: from
// the edge's timestamp, taken in the pin's interrupt, to event_wait()
// having returned it. No wiring: the pin puts out a 997 Hz PWM wave and
// watches its own rising edges, so no task makes them. Nothing else may
// drive the pin: two boards with that pin wired together, both running
// this, see each other's edges (gaps of a few us, and of half a period).
// A timer of the same period (1,003 us) goes through the same loop, for
// comparison. Neither period divides the scheduler's 1 ms tick, so the
// edges fall everywhere in it. TICKS events are counted after WARM, in
// three rounds of each:
//   idle, timer_idle:  nothing else runs
//   busy, timer_busy:  a worker spins, at the program's priority
// Each `@p` line is one run: the fastest wake, the median, the 99th
// percentile and the slowest in us, the mean in hundredths of a us, how
// many took 100 us or more, and the shortest and longest time between two
// events' timestamps. `@pass` if every wait got its event, in order, and
// none was dropped.
// From this folder:
//   microgoose run pin_wake.goose --target s3
import mcu;

struct Stop { why: i64 }
struct Spun { n: i64 }

let WARM = 10;
let TICKS = 1000;
let ROUNDS = 3;

var PIN: i32 = 4;                      // ESP32s: GPIO4. H7: PB0
var WRONG: i64 = 0;
var TOOK: i64[TICKS] = [0; TICKS];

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

fn run(r: i64, mode: u8[:], timer: bool, busy: bool) {
    var s: i64 = -1;
    if busy { s = thread_spawn(spinner); delay_ms(20); }
    var want: i32 = PIN;
    if timer { want = timer_every(1003); }
    else { pin_watch(PIN, RISING, 0); }
    var n = 0;
    var seen = 0;
    var last: i64 = 0;
    var bad = 0;
    var gap_min: i64 = 1000000;
    var gap_max: i64 = 0;
    while seen < WARM + TICKS {
        let src = event_wait(100);
        let now = micros();
        if src != want {
            bad++;
            if src < 0 { break; }
            continue;
        }
        let at = event_us();
        if at < last || at > now { bad++; }
        if seen >= WARM {
            TOOK[n] = now - at;
            n++;
            if at - last < gap_min { gap_min = at - last; }
            if at - last > gap_max { gap_max = at - last; }
        }
        last = at;
        seen++;
    }
    if timer { timer_stop(want); }
    else { pin_watch(PIN, 0, 0); }
    if busy {
        qput(Stop { why: 0 });
        qget<Spun>();
        thread_wait(s);
    }
    var sum = 0;
    var over = 0;
    for i in n {
        sum += TOOK[i];
        if TOOK[i] >= 100 { over++; }
    }
    sort(n);
    if n != TICKS || bad > 0 || event_dropped() > 0 { WRONG++; }
    if n > 0 {
        print("@p round ", r, " ", mode, " n ", n, " us ", TOOK[0], " ", TOOK[n / 2], " ",
              TOOK[n * 99 / 100], " ", TOOK[n - 1], " mean_x100 ", sum * 100 / n,
              " over100 ", over, " gap_us ", gap_min, " ", gap_max,
              " other ", bad, " dropped ", event_dropped());
    } else {
        print("@p round ", r, " ", mode, " n 0 other ", bad);
    }
}

fn main() {
    if adc_bits() == 16 { PIN = 16; }
    print("@meta probe pin_wake cpu_mhz ", cpu_mhz(), " pin ", PIN);
    pwm_start(PIN, 997);
    pwm_duty(PIN, 0.5);
    for r in ROUNDS {
        run(r, "idle", false, false);
        run(r, "busy", false, true);
        run(r, "timer_idle", true, false);
        run(r, "timer_busy", true, true);
    }
    pwm_stop(PIN);
    if WRONG == 0 { print("@pass"); }
    else { print("@fail wrong ", WRONG); }
    print("@done");
}
