// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//
// Where a timer tick's time goes on the ESP32s, from when it was due to
// the program having it: 1,000 ticks of a 1 ms timer after 10 not counted,
// with nothing else running (`idle`), beside a worker that spins (`busy`)
// and beside two (`busy2`, one for each core), three rounds of each.
// `busy_on1` is the port's timer beside one worker that is first put on
// main's core, with the other core idle; all its ticks count, the first
// too.
//
// Each `@w` line is one run's ticks, in us: the lowest, the median, the
// 99th percentile and the highest, and how many took 500 us or more, and
// 100 us or more.
//   disp   from when the tick was due to its callback's timestamp
//   wake   from the timestamp to the program having the tick: what the
//            suite's timer_idle_wake and timer_busy_wake measure
//   total  both
//   back   (ways that raise the waiting task's priority) from due to the
//            task running at its own priority again
// `busy` and `busy2` runs also give `total` by the core the first worker
// last ran on.
//
// `@check four_timers`, at the start and the end: the port's four timers
// at once (check_four() says what must hold). `@pass` if both hold and
// the port missed no tick of the idle runs.
//
// Each `@l` line is a fixed piece of work, timed: on main, alone and while
// a worker takes the ticks of a 1 ms or 100 us timer; and on a worker,
// alone and while main takes them.
//
// The ways:
//   port     timer_every() and event_wait(): the port, from Goose
//   c_task, c_isr, c_gpt   the same wait written in C, three ways to bring
//            the tick (timer_wake.h describes them, and `how`)
// From this folder:
//   python ../../mg.py run timer_wake.goose --target s3 --include timer_wake.h --seconds 200
import std;
import mcu;

extern fn tw_has(v: i32) -> i32;
extern fn tw_cores() -> i32;
extern fn tw_core() -> i32;
extern fn tw_worker_start();
extern fn tw_worker_mark();
extern fn tw_worker_end();
extern fn tw_arm(period: i64) -> i32;
extern fn tw_hw_running() -> i32;
extern fn tw_arm_hw(period: i64);
extern fn tw_worker_here() -> i32;
extern fn tw_reset();
extern fn tw_have(hw: i32);
extern fn tw_rec_have(stamp: i64, hw: i32);
extern fn tw_work(n: i64) -> i64;
extern fn tw_rec(stamp: i64, have: i64, back: i64);
extern fn tw_miss();
extern fn tw_drop(first: i32);
extern fn tw_count(field: i32, wcore: i32) -> i64;
extern fn tw_at(permille: i32, n: i64) -> i64;
extern fn tw_over(us: i32, n: i64) -> i64;
extern fn tw_missed_n() -> i64;
extern fn tw_handed_n() -> i64;
extern fn tw_run(v: i32, how: i32, period: i32, warm: i32, ticks: i32) -> i32;

let PERIOD = 1000;
let WARM = 10;
let TICKS = 1000;
let ROUNDS = 3;

struct Stop { why: i32 }
struct Spun { n: i64 }
struct Took { n: i64 }

var PORT_HW: bool = false;
var SINK: i64 = 0;
var WRONG: i64 = 0;
var ON1_HERE: i64 = 0;
let WORK = 20000000;

// Busy until told to stop, as the suite's spinner is; it also notes the
// core it is on.
thread_fn spinner(first: bool) {
    if first { tw_worker_start(); }
    var n = 0;
    loop {
        n++;
        if first && n % 256 == 0 { tw_worker_mark(); }
        if n % 4096 == 0 {
            let s, ok = qpoll<Stop>();
            if ok { break; }
        }
    }
    if first { tw_worker_end(); }
    qput(Spun { n });
}

fn vname(v: i64) -> u8[:] {
    if v == 1 { return "port"; }
    if v == 2 { return "c_task"; }
    if v == 3 { return "c_isr"; }
    return "c_gpt";
}

fn fname(f: i64) -> u8[:] {
    if f == 0 { return "disp"; }
    if f == 1 { return "wake"; }
    if f == 2 { return "total"; }
    return "back";
}

fn line(round: i64, mode: u8[:], v: i64, how: i64, what: u8[:], n: i64) {
    print("@w round ", round, " ", mode, " ", vname(v), " how ", how, " ", what, " n ", n,
          " us ", tw_at(0, n), " ", tw_at(500, n), " ", tw_at(990, n), " ", tw_at(1000, n),
          " over500 ", tw_over(500, n), " over100 ", tw_over(100, n));
}

fn show(round: i64, mode: u8[:], v: i64, how: i64, busy: bool) {
    var fields = 3;
    if how > 0 { fields = 4; }
    for f in fields {
        let n = tw_count(f as i32, -2);
        line(round, mode, v, how, fname(f), n);
    }
    if busy {
        for wc in 2 {
            let n = tw_count(2, wc as i32);
            if wc == 0 { line(round, mode, v, how, "total_worker_on_0", n); }
            else { line(round, mode, v, how, "total_worker_on_1", n); }
        }
    }
    var due = "esp_timer";
    if v == 1 && PORT_HW { due = "hw_count"; }
    if v == 4 { due = "hw_count"; }
    if v == 1 && !busy { WRONG += tw_missed_n(); }
    print("@n round ", round, " ", mode, " ", vname(v), " how ", how, " missed ", tw_missed_n(),
          " handed_over ", tw_handed_n(), " due ", due);
}

// The port's own timer, driven from Goose. When each tick was due comes
// from esp_timer, read back as the timer starts (`due esp_timer` in the
// `@n` line), or, if the port's timer turns out to be the first hardware
// timer, from that timer's own count as the program has the tick
// (`due hw_count`).
fn port_run(on1: bool) -> bool {
    var id: i32 = -1;
    var armed = false;
    if !PORT_HW {
        for try in 5 {
            id = timer_every(PERIOD);
            if tw_arm(PERIOD) != 0 { armed = true; break; }
            if tw_hw_running() != 0 { PORT_HW = true; break; }
            timer_stop(id);
            delay_ms(3);
        }
        if PORT_HW { timer_stop(id); delay_ms(3); }
        else if !armed { return false; }
    }
    if PORT_HW {
        id = timer_every(PERIOD);
        tw_arm_hw(PERIOD);
    }
    var hw: i32 = 0;
    if PORT_HW { hw = 1; }
    var warm = WARM;
    if on1 {
        // The worker onto this core with the timer running, the ticks
        // that came meanwhile thrown away, and every tick from here
        // counted: the first ones are the point.
        ON1_HERE = tw_worker_here() as i64;
        while event_pending() > 0 { event_wait(0); }
        tw_reset();
        warm = 0;
    }
    for i in warm + TICKS {
        let src = event_wait(100);
        tw_have(hw);
        if src != id { tw_miss(); continue; }
        tw_rec_have(event_us(), hw);
    }
    timer_stop(id);
    tw_drop(warm as i32);
    return true;
}

// Takes ticks until told to stop. With a period, it starts the timer
// itself, so the timer is this worker's.
thread_fn taker(period: i64) {
    var id: i32 = -1;
    if period > 0 { id = timer_every(period as i32); }
    var n = 0;
    loop {
        let src = event_wait(10);
        if src >= 0 { n++; }
        let s, ok = qpoll<Stop>();
        if ok { break; }
    }
    if id >= 0 { timer_stop(id); }
    qput(Took { n });
}

thread_fn worker_work() {
    let t0 = micros();
    SINK = tw_work(WORK);
    qput(Took { n: micros() - t0 });
}

// What a timer's ticks cost a task that computes: a fixed piece of work,
// timed (`@l`).
//   work_on main    main works, alone (`ticks_by none`) or while a worker
//                     takes the ticks of a timer that main started
//                     (`timer_by main`) or the worker did
//   work_on worker  a worker works, alone or while main takes the ticks of
//                     a timer it started
fn load(round: i64) {
    for period in [0, 1000, 100] {
        for who in [0, 1] {
            if period == 0 && who == 1 { continue; }
            var id: i32 = -1;
            var s: i64 = -1;
            if period > 0 {
                if who == 0 { id = timer_every(period as i32); s = thread_spawn(taker, 0); }
                else { s = thread_spawn(taker, period); }
                delay_ms(20);
            }
            let t0 = micros();
            SINK = tw_work(WORK);
            let dt = micros() - t0;
            var took: i64 = 0;
            if period > 0 {
                qput(Stop { why: 0 });
                took = qget<Took>().n;
                thread_wait(s);
                if id >= 0 { timer_stop(id); }
            }
            var by = "none";
            if period > 0 && who == 0 { by = "main"; }
            if period > 0 && who == 1 { by = "worker"; }
            var taken = "none";
            if period > 0 { taken = "worker"; }
            print("@l round ", round, " work_on main period_us ", period, " timer_by ", by,
                  " ticks_by ", taken, " work_us ", dt, " ticks_taken ", took,
                  " dropped ", event_dropped());
        }
        var id: i32 = -1;
        if period > 0 { id = timer_every(period as i32); }
        let s = thread_spawn(worker_work);
        var took: i64 = 0;
        var dt: i64 = 0;
        loop {
            if period > 0 {
                let src = event_wait(10);
                if src >= 0 { took++; }
            } else { delay_ms(1); }
            let w, ok = qpoll<Took>();
            if ok { dt = w.n; break; }
        }
        thread_wait(s);
        if id >= 0 { timer_stop(id); }
        var by = "none";
        if period > 0 { by = "main"; }
        print("@l round ", round, " work_on worker period_us ", period, " timer_by ", by,
              " ticks_by ", by, " work_us ", dt, " ticks_taken ", took,
              " dropped ", event_dropped());
    }
}

// The port's four timers at once, for 200 ms: a fifth must be refused, each
// must tick its count of times (to 2), with timestamps a period apart (to
// 100 us), nothing else may come, and stopping them must leave no event
// queued. Then four more must start and stop.
fn check_four() {
    let periods: i64[4] = [1000, 2000, 3000, 5000];
    var ids: i32[4] = [0; 4];
    var n: i64[4] = [0; 4];
    var last: i64[4] = [0; 4];
    var off: i64[4] = [0; 4];
    var wrong = 0;
    for k in 4 {
        ids[k] = timer_every(periods[k] as i32);
        if ids[k] < 0 { wrong++; }
    }
    let fifth = timer_every(1000);
    if fifth >= 0 { wrong++; timer_stop(fifth); }
    var other = 0;
    let t0 = micros();
    while micros() - t0 < 200000 {
        let src = event_wait(10);
        if src < 0 { continue; }
        var hit = false;
        for k in 4 {
            if src != ids[k] { continue; }
            hit = true;
            let at = event_us();
            if n[k] > 0 {
                var d = at - last[k] - periods[k];
                if d < 0 { d = -d; }
                if d > off[k] { off[k] = d; }
            }
            last[k] = at;
            n[k]++;
        }
        if !hit { other++; }
    }
    for k in 4 { timer_stop(ids[k]); }
    let left = event_pending() as i64;
    for k in 4 {
        let want = 200000 / periods[k];
        if n[k] < want - 2 || n[k] > want + 2 || off[k] > 100 { wrong++; }
    }
    if other > 0 || left > 0 || event_dropped() > 0 { wrong++; }
    var again = 0;
    for k in 4 {
        ids[k] = timer_every(1000);
        if ids[k] >= 0 { again++; }
    }
    for k in 4 { timer_stop(ids[k]); }
    if again != 4 { wrong++; }
    print("@check four_timers fifth ", fifth, " ticks ", n[0], " ", n[1], " ", n[2], " ", n[3],
          " worst_gap_off_us ", off[0], " ", off[1], " ", off[2], " ", off[3], " other ", other,
          " left_queued ", left, " dropped ", event_dropped(), " started_again ", again,
          " wrong ", wrong);
    WRONG += wrong;
}

fn c_run(v: i64, how: i64) -> i64 {
    var got: i64 = -3;
    for try in 5 {
        got = tw_run(v as i32, how as i32, PERIOD as i32, WARM as i32, TICKS as i32) as i64;
        if got != -3 { break; }
        delay_ms(3);
    }
    return got;
}

fn all(round: i64, mode: u8[:], busy: bool) {
    if port_run(false) { show(round, mode, 1, 0, busy); }
    else { print("@skip round ", round, " ", mode, " port: when its ticks were due couldn't be read"); }
    for v in [2, 3, 4] {
        if tw_has(v as i32) == 0 { continue; }
        for how in [0, 1, 2] {
            if how == 2 && !busy { continue; }
            let got = c_run(v, how);
            if got < 0 { print("@skip round ", round, " ", mode, " ", vname(v), " how ", how, " code ", got); }
            else { show(round, mode, v, how, busy); }
        }
    }
}

fn main() {
    delay_ms(500);
    print("@meta cpu_mhz ", cpu_mhz(), " cores ", tw_cores(), " main_core ", tw_core(),
          " c_isr ", tw_has(3), " c_gpt ", tw_has(4));
    check_four();
    for round in ROUNDS {
        all(round, "idle", false);
        let s = thread_spawn(spinner, true);
        delay_ms(20);
        all(round, "busy", true);
        if port_run(true) {
            show(round, "busy_on1", 1, 0, true);
            print("@n round ", round, " busy_on1 worker_put_on_main_core ", ON1_HERE);
        }
        let s2 = thread_spawn(spinner, false);
        delay_ms(20);
        all(round, "busy2", true);
        qput(Stop { why: 0 });
        qput(Stop { why: 0 });
        qget<Spun>();
        qget<Spun>();
        thread_wait(s);
        thread_wait(s2);
        load(round);
    }
    check_four();
    if WRONG == 0 { print("@pass"); }
    else { print("@fail wrong ", WRONG); }
}
