// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//
// MicroGoose benchmark suite, Goose implementation. Every implementation
// (bench/c, bench/rust, ...) runs the same workloads with the same
// parameters and prints the same protocol, which bench/run.py parses:
//
//   @meta <key> <value>            facts about the run
//   @v <bench> <unit> <v> <v> ...  raw measurements, at most 20 per line
//   @check <bench> <value>         the workload's result, compared across
//                                  implementations to prove equal work
//   @heap <after-bench> <bytes>    free heap after a benchmark
//   @done                          the suite finished
//
// docs/benchmarks/methodology.md defines each workload. Change a parameter
// here and it must change in every implementation.
import std;
import mcu;

// Which group to run: "" for all, and "events" for timers and pins.
// bench/run.py --only rewrites this line (in a copy it keeps with the
// results), for boards that can't hold every group's memory at once.
let ONLY = "threads";
// The main program's priority, in steps above its workers' (task_priority):
// bench/run.py --prio-up rewrites this line the same way. 0 in every
// published table; the runs with 1 are in bench/results/priority.
let PRIO_UP = 0;
// How many workers spin beside timer_busy and pin_busy: --busy rewrites it.
let BUSY = 1;

let WARMUP = 2;          // repetitions run but not reported
let REPS = 15;           // repetitions reported

let CRC_BYTES = 16384;
let SORT_N = 2048;
let MANDEL_W = 48;
let MANDEL_H = 32;
let MANDEL_IT = 128;
let MAT_N = 32;
let SCALE_W = 64;
let SCALE_H = 48;
let SCALE_IT = 256;
let QUEUE_MSGS = 2000;
let PING_ROUNDS = 200;
let SPAWN_N = 50;
let TIMER_TICKS = 1000;
let TIMER_US = 1000;
let PIN_EDGES = 1000;
let PIN_HZ = 997;
let FAULT_N = 20;
let CLOCK_READS = 1000;

// ---- output -------------------------------------------------------------

fn emit(name: u8[:], unit: u8[:], vals: i64[:]) {
    var line: u8[>..] = [];
    var k = 0;
    for v in vals {
        if k == 0 { format(line, "@v ", name, " ", unit); }
        format(line, " ", v);
        k++;
        if k == 20 { print(line); line.clear(); k = 0; }
    }
    if k > 0 { print(line); }
}

fn heap(after: u8[:]) { print("@heap ", after, " ", free_heap()); }

// ---- compute workloads -------------------------------------------------

var BUF: u8[CRC_BYTES] = [0; CRC_BYTES];
var A: i32[SORT_N] = [0; SORT_N];
var MA: f32[MAT_N * MAT_N] = [0.0; MAT_N * MAT_N];
var MB: f32[MAT_N * MAT_N] = [0.0; MAT_N * MAT_N];
var MC: f32[MAT_N * MAT_N] = [0.0; MAT_N * MAT_N];

// The one pseudo-random sequence every implementation uses (glibc's LCG).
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

// Heapsort: no recursion and no library sort, so every language runs the
// same comparisons and swaps.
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

// A hash of the sorted array, or 0 if it isn't sorted.
fn sort_check() -> u32 {
    var h: u32 = 0;
    for i in A.len {
        if i > 0 && A[i - 1] > A[i] { return 0; }
        h = h * 31 + (A[i] as! u32);
    }
    return h;
}

fn mandel_row64(py: i64, w: i64, h: i64, maxit: i64) -> i64 {
    var total = 0;
    let cy = -1.0 + 2.0 * py / h;
    for px in w {
        let cx = -2.0 + 3.0 * px / w;
        var x = 0.0;
        var y = 0.0;
        var i = 0;
        while i < maxit && x * x + y * y <= 4.0 {
            let nx = x * x - y * y + cx;
            y = 2.0 * x * y + cy;
            x = nx;
            i++;
        }
        total += i;
    }
    return total;
}

fn mandel64(w: i64, h: i64, maxit: i64) -> i64 {
    var total = 0;
    for py in h { total += mandel_row64(py, w, h, maxit); }
    return total;
}

fn mandel32(w: i64, h: i64, maxit: i64) -> i64 {
    var total = 0;
    for py in h {
        let cy: f32 = -1.0 + 2.0 * py / h;
        for px in w {
            let cx: f32 = -2.0 + 3.0 * px / w;
            var x: f32 = 0.0;
            var y: f32 = 0.0;
            var i = 0;
            while i < maxit && x * x + y * y <= 4.0 {
                let nx = x * x - y * y + cx;
                y = 2.0 * x * y + cy;
                x = nx;
                i++;
            }
            total += i;
        }
    }
    return total;
}

// Inputs are small multiples of 1/4 and 1/2, so every product and sum is
// exact in f32 and the result doesn't depend on fused multiply-adds.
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

fn compute() {
    var t: i64[REPS] = [0; REPS];
    var check: i64 = 0;

    // What reading the clock costs: every other result includes two reads.
    for r in WARMUP + REPS {
        let t0 = micros();
        var last: i64 = 0;
        for i in CLOCK_READS { last = micros(); }
        let dt = last - t0;
        if r >= WARMUP { t[r - WARMUP] = dt; }
    }
    emit("clock_1000", "us", t[..]);
    print("@check clock_1000 ", CLOCK_READS);

    crc_fill();
    for r in WARMUP + REPS {
        let t0 = micros();
        let c = crc32();
        let dt = micros() - t0;
        if r >= WARMUP { t[r - WARMUP] = dt; }
        check = c;
    }
    emit("crc32", "us", t[..]);
    print("@check crc32 ", check);
    heap("crc32");

    for r in WARMUP + REPS {
        sort_fill();
        let t0 = micros();
        heapsort();
        let dt = micros() - t0;
        if r >= WARMUP { t[r - WARMUP] = dt; }
        check = sort_check();
    }
    emit("heapsort", "us", t[..]);
    print("@check heapsort ", check);
    heap("heapsort");

    for r in WARMUP + REPS {
        let t0 = micros();
        let n = mandel64(MANDEL_W, MANDEL_H, MANDEL_IT);
        let dt = micros() - t0;
        if r >= WARMUP { t[r - WARMUP] = dt; }
        check = n;
    }
    emit("mandel_f64", "us", t[..]);
    print("@check mandel_f64 ", check);
    heap("mandel_f64");

    for r in WARMUP + REPS {
        let t0 = micros();
        let n = mandel32(MANDEL_W, MANDEL_H, MANDEL_IT);
        let dt = micros() - t0;
        if r >= WARMUP { t[r - WARMUP] = dt; }
        check = n;
    }
    emit("mandel_f32", "us", t[..]);
    print("@check mandel_f32 ", check);
    heap("mandel_f32");

    mat_fill();
    for r in WARMUP + REPS {
        let t0 = micros();
        matmul();
        let dt = micros() - t0;
        if r >= WARMUP { t[r - WARMUP] = dt; }
        check = mat_check();
    }
    emit("matmul_f32", "us", t[..]);
    print("@check matmul_f32 ", check);
    heap("matmul_f32");
}

// ---- threads and queues -------------------------------------------------

struct Ready { core: i32 }
struct Go { n: i64 }
struct Msg { seq: i64, v: i64 }
struct Ping { k: i64 }
struct Pong { k: i64 }
struct Part { total: i64 }
struct Stop { why: i32 }
struct Spun { n: i64 }

thread_fn producer() {
    qput(Ready { core: core_id() });
    let g = qget<Go>();
    for i in g.n { qput(Msg { seq: i, v: i * 3 }); }
}

thread_fn ponger() {
    qput(Ready { core: core_id() });
    loop {
        let p = qget<Ping>();
        guard p.k >= 0 else { break; }
        qput(Pong { k: p.k });
    }
}

thread_fn noop() {}

thread_fn mandel_part(j: i64, k: i64) {
    var total = 0;
    var py = j;
    while py < SCALE_H {
        total += mandel_row64(py, SCALE_W, SCALE_H, SCALE_IT);
        py += k;
    }
    qput(Part { total });
}

// Busy until told to stop: the load for the "with a busy worker" runs.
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

// Aborts on its first array access: a bug, contained.
thread_fn faulty(i: i64) {
    var a: i64[4] = [1, 2, 3, 4];
    a[i + 4] = 5;
    qput(Part { total: a[0] });
}

// Messages per run of QUEUE_MSGS from a worker to main, timed on main from
// the go message to the last message taken.
fn queue_tput() {
    var t: i64[REPS] = [0; REPS];
    var check: i64 = 0;
    var core: i32 = -1;
    for r in WARMUP + REPS {
        let id = thread_spawn(producer);
        core = qget<Ready>().core;
        let t0 = micros();
        qput(Go { n: QUEUE_MSGS });
        var sum = 0;
        for i in QUEUE_MSGS { sum += qget<Msg>().v; }
        let dt = micros() - t0;
        thread_wait(id);
        if r >= WARMUP { t[r - WARMUP] = dt; }
        check = sum;
    }
    print("@meta queue_worker_core ", core, " main_core ", core_id());
    emit("queue_2000", "us", t[..]);
    print("@check queue_2000 ", check);
    heap("queue_2000");
}

// Round trips main -> worker -> main, each timed: every sample is reported.
fn pingpong() {
    var t: i64[>..] = [];
    let id = thread_spawn(ponger);
    qget<Ready>();
    for r in WARMUP * 10 + PING_ROUNDS * 5 {
        let t0 = micros();
        qput(Ping { k: r });
        let p = qget<Pong>();
        let dt = micros() - t0;
        if r >= WARMUP * 10 && p.k == r { t.push(dt); }
    }
    qput(Ping { k: -1 });
    thread_wait(id);
    emit("pingpong", "us", t[..]);
    print("@check pingpong ", t.len);
    heap("pingpong");
}

fn spawn_wait() {
    var t: i64[>..] = [];
    for r in WARMUP + SPAWN_N {
        let t0 = micros();
        thread_wait(thread_spawn(noop));
        let dt = micros() - t0;
        if r >= WARMUP { t.push(dt); }
    }
    emit("spawn_wait", "us", t[..]);
    print("@check spawn_wait ", t.len);
    heap("spawn_wait");
}

// Mandelbrot split over k workers by interleaved rows, timed from before
// the first spawn to after the last wait.
fn scaling() {
    var serial = 0;
    for k in [1, 2, 4] {
        var t: i64[REPS] = [0; REPS];
        var check = 0;
        for r in WARMUP + REPS {
            let t0 = micros();
            var ids: i64[..4] = [];
            for j in k { ids.push(thread_spawn(mandel_part, j, k)); }
            var total = 0;
            for j in k { total += qget<Part>().total; }
            for id in ids { thread_wait(id); }
            let dt = micros() - t0;
            if r >= WARMUP { t[r - WARMUP] = dt; }
            check = total;
        }
        var name: u8[>..] = [];
        format(name, "scale_", k, "w");
        emit(name[..], "us", t[..]);
        print("@check ", name, " ", check);
        heap(name[..]);
    }
    // the same work on main, no workers: what a worker costs
    var t: i64[REPS] = [0; REPS];
    for r in WARMUP + REPS {
        let t0 = micros();
        serial = mandel64(SCALE_W, SCALE_H, SCALE_IT);
        let dt = micros() - t0;
        if r >= WARMUP { t[r - WARMUP] = dt; }
    }
    emit("scale_main", "us", t[..]);
    print("@check scale_main ", serial);
}

// BUSY spinners, started and stopped around a "with a busy worker" run.
var SPINNERS: i64[4] = [0; 4];

fn busy_start() {
    for k in BUSY { SPINNERS[k] = thread_spawn(spinner); }
}

fn busy_stop() {
    for k in BUSY { qput(Stop { why: 0 }); }
    for k in BUSY { qget<Spun>(); }
    for k in BUSY { thread_wait(SPINNERS[k]); }
}

// A 1 ms timer: the interval between ticks' timestamps, and how long after
// its timestamp the program got each tick.
fn timer_run(name: u8[:]) {
    var gaps: i64[>..] = [];
    var wake: i64[>..] = [];
    var missed = 0;
    let id = timer_every(TIMER_US);
    var last: i64 = -1;
    for i in TIMER_TICKS + 10 {
        let src = event_wait(100);
        let now = micros();
        if src != id { missed++; continue; }
        let at = event_us();
        if i >= 10 {
            wake.push(now - at);
            if last >= 0 { gaps.push(at - last); }
        }
        last = at;
    }
    timer_stop(id);
    var gn: u8[>..] = [];
    format(gn, name, "_gap");
    var wn: u8[>..] = [];
    format(wn, name, "_wake");
    emit(gn[..], "us", gaps[..]);
    emit(wn[..], "us", wake[..]);
    print("@check ", name, " ", missed);
}

fn timers() {
    timer_run("timer_idle");
    heap("timer_idle");
    busy_start();
    timer_run("timer_busy");
    busy_stop();
    heap("timer_busy");
}

// A pin's rising edges: the interval between edges' timestamps, and how long
// after its timestamp the program got each edge. The pin puts out a PWM wave
// and watches itself, so no task makes the edges and no wire is needed. The
// wave's period (1,003 us) doesn't divide the scheduler's 1 ms tick, so the
// edges fall everywhere in it.
fn pin_run(name: u8[:], pin: i32) {
    var gaps: i64[>..] = [];
    var wake: i64[>..] = [];
    var missed = 0;
    pin_watch(pin, RISING, 0);
    var last: i64 = -1;
    for i in PIN_EDGES + 10 {
        let src = event_wait(100);
        let now = micros();
        if src != pin { missed++; continue; }
        let at = event_us();
        if i >= 10 {
            wake.push(now - at);
            if last >= 0 { gaps.push(at - last); }
        }
        last = at;
    }
    pin_watch(pin, 0, 0);
    var gn: u8[>..] = [];
    format(gn, name, "_gap");
    var wn: u8[>..] = [];
    format(wn, name, "_wake");
    emit(gn[..], "us", gaps[..]);
    emit(wn[..], "us", wake[..]);
    print("@check ", name, " ", missed);
}

fn pins() {
    var pin: i32 = 4;                  // ESP32s: GPIO4
    if adc_bits() == 16 { pin = 16; }  // H7: PB0
    pwm_start(pin, PIN_HZ);
    pwm_duty(pin, 0.5);
    pin_run("pin_idle", pin);
    heap("pin_idle");
    busy_start();
    pin_run("pin_busy", pin);
    busy_stop();
    pwm_stop(pin);
    heap("pin_busy");
}

// A contained worker that aborts: from the spawn to the supervisor knowing.
// The heap is checked after, to catch a leak per fault.
fn faults() {
    var t: i64[>..] = [];
    var caught = 0;
    let before = free_heap();
    for r in FAULT_N {
        var why: u8[>..] = [];
        let t0 = micros();
        let ok = thread_wait(thread_spawn_contained(faulty, r), why);
        let dt = micros() - t0;
        if !ok && why.len > 0 { caught++; }
        t.push(dt);
    }
    // and a normal worker still runs after them
    thread_wait(thread_spawn(noop));
    emit("fault_contained", "us", t[..]);
    print("@check fault_contained ", caught);
    print("@meta fault_heap_delta ", free_heap() - before);
    heap("fault_contained");
}

fn main() {
    print("@meta impl goose");
    print("@meta cpu_mhz ", cpu_mhz());
    print("@meta main_core ", core_id());
    print("@meta hardware_threads ", hardware_threads());
    print("@meta only ", ONLY);
    print("@meta prio_up ", PRIO_UP, " busy ", BUSY);
    if PRIO_UP > 0 { task_priority(PRIO_UP); }
    heap("start");
    if ONLY == "" || ONLY == "compute" { compute(); }
    if ONLY == "" || ONLY == "threads" { queue_tput(); pingpong(); spawn_wait(); }
    if ONLY == "" || ONLY == "scaling" { scaling(); }
    if ONLY == "" || ONLY == "timers" || ONLY == "events" { timers(); }
    if ONLY == "" || ONLY == "pins" || ONLY == "events" { pins(); }
    if ONLY == "" || ONLY == "faults" { faults(); }
    print("@done");
}
