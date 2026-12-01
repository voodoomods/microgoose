// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//
// What the suite's heapsort and matmul_f32 cost against C, and why. Each
// is the suite's own (bench/goose/bench.goose, copied as it is), timed
// beside C versions (loops_costs.h) that add Goose's ingredients to
// bench/c's code one at a time: 64-bit indexes, the bounds checks the
// compiler keeps, the "sum terms in blocks of 8" loop shape, and each
// float operation rounded on its own. Variant 0 is Goose. Each runs 2
// times not counted, then 15, in three rounds (`round 0` to `round 2`);
// the lines give the fastest, the median and the slowest run in µs, and
// the result, which must be the same in every line of a benchmark. From
// this folder:
//   python ../../mg.py run loops_costs.goose --target s3 --include loops_costs.h --seconds 60
import std;
import mcu;

extern fn lc_heap_fill();
extern fn lc_heap(v: i64);
extern fn lc_heap_check() -> i64;
extern fn lc_mat_fill();
extern fn lc_mat(v: i64);
extern fn lc_mat_check() -> i64;

let WARMUP = 2;
let REPS = 15;
let ROUNDS = 3;
let SORT_N = 2048;
let MAT_N = 32;

var A: i32[SORT_N] = [0; SORT_N];
var MA: f32[MAT_N * MAT_N] = [0.0; MAT_N * MAT_N];
var MB: f32[MAT_N * MAT_N] = [0.0; MAT_N * MAT_N];
var MC: f32[MAT_N * MAT_N] = [0.0; MAT_N * MAT_N];

fn lcg(s: u32) -> u32 { s * 1103515245 + 12345 }

fn sort_fill() {
    var s: u32 = 2;
    for i in A.len { s = lcg(s); A[i] = (s >> 1) as! i32; }
}

fn sift_down(start: i64, end: i64) {
    var root = start;
    loop {
        let child = 2 * root + 1;
        if child > end { break; }
        var sw = root;
        if A[sw] < A[child] { sw = child; }
        if child + 1 <= end && A[sw] < A[child + 1] { sw = child + 1; }
        if sw == root { break; }
        let t = A[root];
        A[root] = A[sw];
        A[sw] = t;
        root = sw;
    }
}

fn heapsort() {
    let n = A.len;
    var start = (n - 2) / 2;
    while start >= 0 { sift_down(start, n - 1); start--; }
    var end = n - 1;
    while end > 0 {
        let t = A[end];
        A[end] = A[0];
        A[0] = t;
        end--;
        sift_down(0, end);
    }
}

fn sort_check() -> u32 {
    var h: u32 = 0;
    for i in A.len {
        if i > 0 && A[i - 1] > A[i] { return 0; }
        h = h * 31 + (A[i] as! u32);
    }
    return h;
}

fn mat_fill() {
    for i in MAT_N {
        for j in MAT_N {
            MA[i * MAT_N + j] = ((i * j) % 7 - 3) * 0.25;
            MB[i * MAT_N + j] = ((i + j) % 5 - 2) * 0.5;
        }
    }
}

fn matmul() {
    for i in MAT_N {
        for j in MAT_N {
            var s: f32 = 0.0;
            for k in MAT_N { s += MA[i * MAT_N + k] * MB[k * MAT_N + j]; }
            MC[i * MAT_N + j] = s;
        }
    }
}

fn mat_check() -> i64 {
    var s: f64 = 0.0;
    for v in MC { s += v; }
    return (s * 4.0) as i64;
}

// The variants, as loops_costs.h numbers them.
let HEAP_VARIANTS = 5;
let MAT_VARIANTS = 6;

fn hname(v: i64) -> u8[:] {
    if v == 0 { return "goose"; }
    if v == 1 { return "c_ref"; }
    if v == 2 { return "c_i64"; }
    if v == 3 { return "c_i32_idx"; }
    return "c_i64_idx";
}

fn mname(v: i64) -> u8[:] {
    if v == 0 { return "goose"; }
    if v == 1 { return "c_ref_fma"; }
    if v == 2 { return "c_ref"; }
    if v == 3 { return "c_i32_b8"; }
    if v == 4 { return "c_i64_b8"; }
    return "c_i64";
}

// min, median and max of the reported repetitions, in us
fn show(bench: u8[:], name: u8[:], round: i64, t: i64[:], check: i64) {
    var s: i64[REPS] = [0; REPS];
    for i in REPS { s[i] = t[i]; }
    for i in REPS {
        var j = i;
        while j > 0 && s[j - 1] > s[j] { let x = s[j]; s[j] = s[j - 1]; s[j - 1] = x; j--; }
    }
    print("@p ", bench, " ", name, " round ", round, " min ", s[0], " med ", s[REPS / 2],
          " max ", s[REPS - 1], " check ", check);
}

fn heap_variant(v: i64, round: i64) {
    var t: i64[REPS] = [0; REPS];
    var check: i64 = 0;
    for r in WARMUP + REPS {
        var dt: i64 = 0;
        if v == 0 {
            sort_fill();
            let t0 = micros();
            heapsort();
            dt = micros() - t0;
            check = sort_check();
        } else {
            lc_heap_fill();
            let t0 = micros();
            lc_heap(v);
            dt = micros() - t0;
            check = lc_heap_check();
        }
        if r >= WARMUP { t[r - WARMUP] = dt; }
    }
    show("heapsort", hname(v), round, t[..], check);
}

fn mat_variant(v: i64, round: i64) {
    var t: i64[REPS] = [0; REPS];
    var check: i64 = 0;
    for r in WARMUP + REPS {
        var dt: i64 = 0;
        if v == 0 {
            let t0 = micros();
            matmul();
            dt = micros() - t0;
            check = mat_check();
        } else {
            let t0 = micros();
            lc_mat(v);
            dt = micros() - t0;
            check = lc_mat_check();
        }
        if r >= WARMUP { t[r - WARMUP] = dt; }
    }
    show("matmul_f32", mname(v), round, t[..], check);
}

fn main() {
    delay_ms(500);
    print("@meta cpu_mhz ", cpu_mhz());
    print("@meta probe loops_costs");
    mat_fill();
    lc_mat_fill();
    for round in ROUNDS {
        for v in HEAP_VARIANTS { heap_variant(v, round); }
        for v in MAT_VARIANTS { mat_variant(v, round); }
    }
    print("@done");
}
