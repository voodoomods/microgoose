// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//
// What a read of the clock costs, and whether the clock is right.
//
// Costs: 1,000 reads, timed with the CPU's cycle counter, 15 times after 2
// not counted, in three rounds (`round 0` to `round 2`). Each `@c` line
// gives the fastest, the median and the slowest 1,000 reads, in cycles and
// in ns.
//   goose_bench  the bench's clock_1000 loop, timed with micros() itself
//                  (`@b`, in us)
//   goose        the same loop, timed with the cycle counter
//   c_...        the port's clock called from C, and on the STM32H7 the
//                  parts of a read (clock_costs.h lists them)
//
// Checks, until 23 s after boot: on the H7 the 32-bit cycle counter under
// the clock wraps every 10.74 s, so that is two wraps.
//   alone     main reads micros(), a count of cycles the probe keeps for
//               itself (the H7 only) and clock_gettime(), over and over,
//               until 19 s. No read may be earlier than the one before,
//               and micros() must stay within 3 us of clock_gettime() and
//               of the probe's own count. The two clocks needn't start
//               together (on the ESP32s micros() is esp_timer's): the
//               check takes how far apart they are at its start, prints
//               it (`micros_ahead_us`), and holds them to it.
//   together  for 4 s more, a worker reads the clock the same way while a
//               1 kHz timer's interrupt stamps events with it and main
//               takes them. No read may go back in either thread, and no
//               event's time may be before the last event's or after the
//               micros() read once main has it.
//   delay     delay_ms(50) must take 50 to 52 ms by micros(), and on the
//               H7 the same by the probe's own count, to 3 us.
// `@pass` if every count of wrong reads is 0. From this folder:
//   python ../../mg.py run clock_costs.goose --target h7 --include clock_costs.h --seconds 60
import std;
import mcu;

extern fn cc_board() -> i32;                 // 1: an ESP32; 2: the H7
extern fn cc_variants() -> i64;              // C variants, numbered from 1
extern fn cc_lap() -> i64;                   // cycles since the last call
extern fn cc_run(v: i64, n: i64) -> i64;     // cycles for n reads of variant v
extern fn cc_ref_us() -> i64;                // the probe's own count; -1: none
extern fn cc_ts_us() -> i64;                 // clock_gettime() in us; -1: a bad tv_nsec

let READS = 1000;
let WARMUP = 2;
let REPS = 15;
let ROUNDS = 3;
let ALONE_UNTIL_US = 19000000;
let TOGETHER_US = 4000000;

struct Seen { reads: i64, wrong: i64 }

var SINK: i64 = 0;

fn cname(v: i64) -> u8[:] {
    if v == 1 { return "c_mg_micros"; }
    if v == 2 { return "c_clock_gettime"; }
    if v == 3 { return "c_cycles64"; }
    if v == 4 { return "c_div_us"; }
    if v == 5 { return "c_to_ns"; }
    if v == 6 { return "c_timespec"; }
    if v == 7 { return "c_micros"; }
    if v == 8 { return "c_track"; }
    return "c_base";
}

// the fastest, the median and the slowest of the counted repetitions
fn spread(t: i64[:]) -> i64, i64, i64 {
    var s: i64[REPS] = [0; REPS];
    for i in REPS { s[i] = t[i]; }
    for i in REPS {
        var j = i;
        while j > 0 && s[j - 1] > s[j] { let x = s[j]; s[j] = s[j - 1]; s[j - 1] = x; j--; }
    }
    return s[0], s[REPS / 2], s[REPS - 1];
}

fn show(name: u8[:], round: i64, t: i64[:]) {
    let lo, med, hi = spread(t);
    let mhz = cpu_mhz() as i64;
    print("@c ", name, " round ", round, " reads ", READS, " cycles ", lo, " ", med, " ", hi,
          " ns ", lo * 1000 / mhz, " ", med * 1000 / mhz, " ", hi * 1000 / mhz);
}

fn goose_bench(round: i64) {
    var t: i64[REPS] = [0; REPS];
    for r in WARMUP + REPS {
        let t0 = micros();
        var last: i64 = 0;
        for i in READS { last = micros(); }
        let dt = last - t0;
        if r >= WARMUP { t[r - WARMUP] = dt; }
    }
    let lo, med, hi = spread(t[..]);
    print("@b goose_bench round ", round, " reads ", READS, " us ", lo, " ", med, " ", hi);
}

fn goose_reads(round: i64) {
    var t: i64[REPS] = [0; REPS];
    for r in WARMUP + REPS {
        var last: i64 = 0;
        cc_lap();
        for i in READS { last = micros(); }
        let dt = cc_lap();
        SINK = last;
        if r >= WARMUP { t[r - WARMUP] = dt; }
    }
    show("goose", round, t[..]);
}

fn c_reads(v: i64, round: i64) {
    var t: i64[REPS] = [0; REPS];
    for r in WARMUP + REPS {
        let dt = cc_run(v, READS);
        if r >= WARMUP { t[r - WARMUP] = dt; }
    }
    show(cname(v), round, t[..]);
}

// How far micros() is ahead of clock_gettime(): from the closest pair of
// micros() around a read of it, in 16 tries.
fn micros_ahead() -> i64 {
    var ahead: i64 = 0;
    var best: i64 = 1000000000;
    for i in 16 {
        let a = micros();
        let t = cc_ts_us();
        let b = micros();
        if b - a < best { best = b - a; ahead = (a + b) / 2 - t; }
    }
    return ahead;
}

// Main alone, until `until_us` on the clock. Returns the wrong reads.
fn check_alone(until_us: i64) -> i64 {
    let have_ref = cc_ref_us() >= 0;
    // How far the probe's count runs behind the port's: from the closest
    // pair of micros() around a read of it, in 16 tries.
    var off: i64 = 0;
    var best: i64 = 1000000000;
    if have_ref {
        for i in 16 {
            let a = micros();
            let r = cc_ref_us();
            let b = micros();
            if b - a < best { best = b - a; off = (a + b) / 2 - r; }
        }
    }
    let ahead = micros_ahead();
    var reads = 0;
    var back = 0;
    var off_ref = 0;
    var bad_ts = 0;
    var worst: i64 = 0;
    var prev = micros();
    let from = prev;
    while prev < until_us {
        let a = micros();
        let r = cc_ref_us();
        let t = cc_ts_us();
        let b = micros();
        if a < prev || b < a { back++; }
        if t < 0 || t + ahead < a - 3 || t + ahead > b + 3 { bad_ts++; }
        if have_ref {
            let e = r + off;
            var err: i64 = 0;
            if e < a - 3 { err = a - 3 - e; }
            if e > b + 3 { err = e - b - 3; }
            if err > 0 { off_ref++; }
            if err > worst { worst = err; }
        }
        prev = b;
        reads++;
    }
    print("@check alone from_us ", from, " to_us ", prev, " reads ", reads, " went_back ", back,
          " micros_ahead_us ", ahead, " off_clock_gettime ", bad_ts, " reference ", have_ref,
          " off_reference ", off_ref, " worst_us ", worst);
    return back + bad_ts + off_ref;
}

thread_fn reader(us: i64, ahead: i64) {
    var reads = 0;
    var wrong = 0;
    let t0 = micros();
    var prev = t0;
    while prev - t0 < us {
        let a = micros();
        let t = cc_ts_us();
        let b = micros();
        if a < prev || b < a || t < 0 || t + ahead < a - 3 || t + ahead > b + 3 { wrong++; }
        prev = b;
        reads++;
    }
    qput(Seen { reads: reads, wrong: wrong });
}

// A worker reading, a timer's interrupt stamping, and main taking the
// events, for `us`. Returns the wrong reads and stamps.
fn check_together(us: i64) -> i64 {
    let id = thread_spawn(reader, us, micros_ahead());
    let tid = timer_every(1000);
    var ticks = 0;
    var other = 0;
    var back = 0;
    var bad_stamp = 0;
    var last_at: i64 = -1;
    let t0 = micros();
    var prev = t0;
    while prev - t0 < us {
        let before = micros();
        let src = event_wait(10);
        let now = micros();
        if before < prev || now < before { back++; }
        prev = now;
        if src != tid { other++; continue; }
        let at = event_us();
        if at > now || at < last_at { bad_stamp++; }
        last_at = at;
        ticks++;
    }
    timer_stop(tid);
    let s = qget<Seen>();
    thread_wait(id);
    print("@check together from_us ", t0, " to_us ", prev, " ticks ", ticks, " waits_without_one ", other,
          " went_back ", back, " bad_stamp ", bad_stamp, " dropped ", event_dropped(),
          " worker_reads ", s.reads, " worker_wrong ", s.wrong);
    return back + bad_stamp + s.wrong;
}

// delay_ms() waits on the same clock. Returns 1 if it took the wrong time.
fn check_delay(ms: i32) -> i64 {
    let have_ref = cc_ref_us() >= 0;
    let r0 = cc_ref_us();
    let a = micros();
    delay_ms(ms);
    let b = micros();
    let r1 = cc_ref_us();
    let want = ms as i64 * 1000;
    var wrong = 0;
    if b - a < want || b - a > want + 2000 { wrong = 1; }
    // the reference's reads are outside micros()'s, and at most 3 us longer
    if have_ref && (r1 - r0 < b - a || r1 - r0 > b - a + 3) { wrong = 1; }
    print("@check delay_ms ", ms, " micros ", b - a, " reference ", r1 - r0, " wrong ", wrong);
    return wrong;
}

fn main() {
    delay_ms(500);
    print("@meta cpu_mhz ", cpu_mhz());
    print("@meta probe clock_costs board ", cc_board());
    cc_ref_us();
    for round in ROUNDS {
        goose_bench(round);
        goose_reads(round);
        for v in cc_variants() { c_reads(v + 1, round); }
    }
    var wrong = check_delay(50);
    wrong += check_alone(ALONE_UNTIL_US);
    wrong += check_together(TOGETHER_US);
    if wrong == 0 { print("@pass"); } else { print("@fail wrong ", wrong); }
    print("@done");
}
