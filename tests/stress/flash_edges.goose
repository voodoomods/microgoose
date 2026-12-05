// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//
// Whether a pin's events keep coming while the program writes to flash.
// On the ESP32s, ESP-IDF turns the flash cache off for each erase and
// write, and lets only interrupts in internal RAM run meanwhile. The pin's
// interrupt is one of them, so all it calls has to be in internal RAM
// too: before 2026-12-05 it read the pin's level with gpio_get_level(),
// which is in flash (docs/benchmarks/optimizations.md, section 14). A pin
// puts out a 997 Hz wave and watches its own rising edges while the
// program writes a file of about 7 KB under flash/, WRITES times, in two
// rounds:
//   queued:  main takes the events after each write, from the queue
//   handed:  a worker waits for them, 10 ms at a time, while main writes,
//            so each is handed to it as it comes
// Each `@p` line is a round: the writes that succeeded, the edges counted
// (pin_count), the events got (by main, by the worker, and left over),
// how many were dropped, and the slowest write in ms.
// `@pass` if every write succeeded and every round got every edge once
// and dropped none. ESP32s only: the H7 keeps no files under flash/ yet.
// From this folder:
//   microgoose run flash_edges.goose --target s3
import std;
import os;
import mcu;

struct Stop { why: i64 }
struct Got { n: i64 }

let WRITES = 30;

var PIN: i32 = 4;
var WRONG: i64 = 0;
var TEXT: u8[>..] = [];

// Waits 10 ms at a time and counts the pin's events, until told to stop.
thread_fn waiter() {
    var n = 0;
    loop {
        if event_wait(10) == PIN { n++; }
        let s, ok = qpoll<Stop>();
        if ok { break; }
    }
    qput(Got { n });
}

fn round(name: u8[:], worker: bool) {
    let dropped0 = event_dropped();
    pwm_start(PIN, 997);
    pwm_duty(PIN, 0.5);
    pin_watch(PIN, RISING, 0);
    var id = 0;
    if worker { id = thread_spawn(waiter); }
    var mine = 0;
    var written = 0;
    var slowest = 0;
    for i in WRITES {
        let t0 = millis();
        if write_file("flash/flash_edges.txt", TEXT) { written++; }
        let t = millis() - t0;
        if t > slowest { slowest = t; }
        if !worker {
            while event_wait(0) == PIN { mine++; }
        }
    }
    pwm_stop(PIN);
    delay_ms(5);                       // the last edge's event is in by now
    var theirs = 0;
    if worker {
        qput(Stop { why: 0 });
        theirs = qget<Got>().n;
        thread_wait(id);
    }
    var left = 0;
    while event_wait(0) == PIN { left++; }
    let counted = pin_count(PIN);
    pin_watch(PIN, 0, 0);
    let dropped = event_dropped() - dropped0;
    let got = mine + theirs + left;
    if written != WRITES || got != counted || dropped != 0 || counted == 0 { WRONG++; }
    print("@p ", name, " writes ", written, " counted ", counted, " got ", got, " main ", mine,
          " worker ", theirs, " left ", left, " dropped ", dropped, " slowest_ms ", slowest);
}

fn main() {
    print("@meta probe flash_edges cpu_mhz ", cpu_mhz(), " pin ", PIN);
    for i in 400 { format(TEXT, "line ", i, " of the file\n"); }
    round("queued", false);
    round("handed", true);
    if WRONG == 0 { print("@pass"); }
    else { print("@fail wrong ", WRONG); }
    print("@done");
}
