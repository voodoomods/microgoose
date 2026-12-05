// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//
// What the suite's crc32 costs against C, and why. Goose's is the suite's
// own (bench/goose/bench.goose, copied as it is), timed beside C versions
// (crc_costs.h): bench/c's, and the same with Goose's 64-bit loop
// counters. Variant 0 is Goose. Each runs 2 times not counted, then 15, in
// three rounds (`round 0` to `round 2`); the lines give the fastest, the
// median and the slowest run in µs, and the CRC, which must be the same in
// every line. From this folder:
//   microgoose run crc_costs.goose --target pico2w --include crc_costs.h --seconds 60
import std;
import mcu;

extern fn cc_fill();
extern fn cc_crc(v: i64) -> i64;

let WARMUP = 2;
let REPS = 15;
let ROUNDS = 3;
let CRC_BYTES = 16384;

var BUF: u8[CRC_BYTES] = [0; CRC_BYTES];

fn lcg(s: u32) -> u32 { s * 1103515245 + 12345 }

fn crc_fill() {
    var s: u32 = 1;
    for i in BUF.len { s = lcg(s); BUF[i] = (s >> 16) as! u8; }
}

// Bitwise CRC-32 (IEEE, reflected), no table: integer shifts and branches.
fn crc32() -> u32 {
    var c: u32 = 0xFFFFFFFF;
    for b in BUF {
        c ^= b;
        for k in 8 {
            if c & 1 != 0 { c = (c >> 1) ^ 0xEDB88320; } else { c = c >> 1; }
        }
    }
    return ~c;
}

// The variants, as crc_costs.h numbers them.
let VARIANTS = 4;

fn vname(v: i64) -> u8[:] {
    if v == 0 { return "goose"; }
    if v == 1 { return "c_ref"; }
    if v == 2 { return "c_k64"; }
    return "c_i64";
}

// min, median and max of the reported repetitions, in us
fn show(name: u8[:], round: i64, t: i64[:], check: i64) {
    var s: i64[REPS] = [0; REPS];
    for i in REPS { s[i] = t[i]; }
    for i in REPS {
        var j = i;
        while j > 0 && s[j - 1] > s[j] { let x = s[j]; s[j] = s[j - 1]; s[j - 1] = x; j--; }
    }
    print("@p crc32 ", name, " round ", round, " min ", s[0], " med ", s[REPS / 2],
          " max ", s[REPS - 1], " check ", check);
}

fn variant(v: i64, round: i64) {
    var t: i64[REPS] = [0; REPS];
    var check: i64 = 0;
    for r in WARMUP + REPS {
        var dt: i64 = 0;
        if v == 0 {
            let t0 = micros();
            let c = crc32();
            dt = micros() - t0;
            check = c as i64;
        } else {
            let t0 = micros();
            let c = cc_crc(v);
            dt = micros() - t0;
            check = c;
        }
        if r >= WARMUP { t[r - WARMUP] = dt; }
    }
    show(vname(v), round, t[..], check);
}

fn main() {
    delay_ms(500);
    print("@meta cpu_mhz ", cpu_mhz());
    print("@meta probe crc_costs");
    crc_fill();
    cc_fill();
    for round in ROUNDS {
        for v in VARIANTS { variant(v, round); }
    }
    print("@done");
}
