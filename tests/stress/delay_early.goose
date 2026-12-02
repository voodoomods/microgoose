// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//
// Whether delay_ms(n) ever returns before n ms have passed, and how much
// of a wait is left to other tasks.
//
// Each `@d` line is many delay_ms(ms) calls, each timed with micros():
//   spread  before each call the probe spins for 0 to 999 us, a different
//             length each time, so the calls start at every point in the
//             1 ms tick
//   loop    the calls come one after another, as in a program's loop
//   worker  as spread, from a worker thread
// and gives, in us: the shortest wait (`earliest_us`), the mean and the
// longest; `early`, the calls that took less than ms * 1000 us; and
// `late`, those that took 1 ms more than that, or longer.
//
// `not_idle_us` (the ESP32s only, and not for the worker) is the time per
// call that a core had something to run during the wait, beyond what it
// has during a plain vTaskDelay(): delay_early.h adds up the cycles each
// core's idle task ran, and the first `@cal` lines are those over three
// vTaskDelay(200). Near 0 is a wait that blocks from start to end; near
// ms * 1000 would be one that spins all the way. The last `@cal` line is
// the same measure of a wait the probe makes itself, 300 us spun and then
// 3 ms blocked, where it should read about 300.
//
// `@pass` if no call was early. From this folder:
//   python ../../mg.py run delay_early.goose --target s3 --include delay_early.h --seconds 60
import std;
import mcu;

extern fn de_cores() -> i32;             // cores with an idle count; 0: none
extern fn de_count(on: i32);             // count the idle tasks' cycles, or stop
extern fn de_mark();
extern fn de_since(core: i32) -> i64;    // a core's idle cycles since de_mark()
extern fn de_block_ms(ms: i32);          // vTaskDelay(), not the port's delay_ms()

struct Run { calls: i64, early: i64, late: i64, lo: i64, hi: i64, sum: i64, idle0: i64, idle1: i64 }

fn spin_us(us: i64) {
    let t = micros();
    var n = 0;
    while micros() - t < us { n++; }
}

fn run(ms: i32, calls: i64, spread: bool) -> Run {
    let want = ms as i64 * 1000;
    var r = Run { calls: calls, early: 0, late: 0, lo: 1000000000, hi: 0, sum: 0, idle0: 0, idle1: 0 };
    for i in calls {
        if spread { spin_us((i * 37) % 1000); }
        de_mark();
        let a = micros();
        delay_ms(ms);
        let dt = micros() - a;
        r.idle0 += de_since(0);
        r.idle1 += de_since(1);
        if dt < want { r.early++; }
        if dt >= want + 1000 { r.late++; }
        if dt < r.lo { r.lo = dt; }
        if dt > r.hi { r.hi = dt; }
        r.sum += dt;
    }
    return r;
}

// cal_us, cal0, cal1: a known wait and each core's idle cycles over it.
fn not_idle(r: Run, cores: i64, cal_us: i64, cal0: i64, cal1: i64) -> i64 {
    if cal0 <= 0 { return -1; }
    var busy = r.sum - r.idle0 * cal_us / cal0;
    if cores > 1 && cal1 > 0 { busy += r.sum - r.idle1 * cal_us / cal1; }
    return busy / r.calls;
}

fn show(mode: u8[:], ms: i32, r: Run, cores: i64, cal_us: i64, cal0: i64, cal1: i64) -> i64 {
    if cores > 0 {
        print("@d ms ", ms, " mode ", mode, " calls ", r.calls, " early ", r.early, " earliest_us ", r.lo,
              " mean_us ", r.sum / r.calls, " latest_us ", r.hi, " late ", r.late,
              " not_idle_us ", not_idle(r, cores, cal_us, cal0, cal1));
    } else {
        print("@d ms ", ms, " mode ", mode, " calls ", r.calls, " early ", r.early, " earliest_us ", r.lo,
              " mean_us ", r.sum / r.calls, " latest_us ", r.hi, " late ", r.late);
    }
    return r.early;
}

thread_fn worker(ms: i64, calls: i64) {
    qput(run(ms as i32, calls, true));
}

fn main() {
    delay_ms(500);
    let cores = de_cores() as i64;
    print("@meta cpu_mhz ", cpu_mhz());
    print("@meta probe delay_early idle_counts_on_cores ", cores);

    var cal_us: i64 = 0;
    var cal0: i64 = 0;
    var cal1: i64 = 0;
    if cores > 0 {
        de_count(1);
        de_block_ms(50);
        for i in 3 {
            de_mark();
            let a = micros();
            de_block_ms(200);
            let us = micros() - a;
            let c0 = de_since(0);
            let c1 = de_since(1);
            print("@cal vTaskDelay_ms 200 us ", us, " idle0 ", c0, " idle1 ", c1);
            cal_us += us;
            cal0 += c0;
            cal1 += c1;
        }
        // The count against a wait whose answer is known: 300 us spun,
        // then 3 ms blocked.
        var k = Run { calls: 300, early: 0, late: 0, lo: 0, hi: 0, sum: 0, idle0: 0, idle1: 0 };
        for i in k.calls {
            de_mark();
            let a = micros();
            spin_us(300);
            de_block_ms(3);
            k.sum += micros() - a;
            k.idle0 += de_since(0);
            k.idle1 += de_since(1);
        }
        print("@cal spin_us 300 vTaskDelay_ms 3 calls ", k.calls, " mean_us ", k.sum / k.calls,
              " not_idle_us ", not_idle(k, cores, cal_us, cal0, cal1));
    }

    var early = 0;
    early += show("spread", 1, run(1, 1000, true), cores, cal_us, cal0, cal1);
    early += show("loop", 1, run(1, 1000, false), cores, cal_us, cal0, cal1);
    early += show("spread", 2, run(2, 1000, true), cores, cal_us, cal0, cal1);
    early += show("loop", 2, run(2, 1000, false), cores, cal_us, cal0, cal1);
    early += show("spread", 10, run(10, 300, true), cores, cal_us, cal0, cal1);
    early += show("loop", 10, run(10, 300, false), cores, cal_us, cal0, cal1);
    early += show("spread", 50, run(50, 100, true), cores, cal_us, cal0, cal1);
    early += show("loop", 50, run(50, 100, false), cores, cal_us, cal0, cal1);

    let id = thread_spawn(worker, 10, 100);
    let w = qget<Run>();
    thread_wait(id);
    early += show("worker", 10, w, 0, 0, 0, 0);
    de_count(0);

    if early == 0 { print("@pass"); } else { print("@fail early ", early); }
    print("@done");
}
