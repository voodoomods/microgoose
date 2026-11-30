// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//
// Timed queue waits after the wall clock is set, as `ntp_sync` sets it.
// The runtime's deadline for `qget<T>(ms)` is on the monotonic clock, which
// counts from boot; setting the wall clock mustn't change how long the
// wait lasts, or keep a message from arriving during it.
//   1. a worker sends a message after 20 ms; main waits up to 500 ms for it
//   2. main waits 50 ms for a message nobody sends
// Each before and after the wall clock is set. From this folder:
//   python ../../mg.py run wall_clock.goose --target s3 --include wall_clock.h
import mcu;

extern fn wall_clock_set() -> i32;

struct Late { ms: i64 }
struct Never { n: i64 }

thread_fn late_sender(ms: i32) {
    delay_ms(ms);
    qput(Late { ms: ms });
}

// The sender's delay_ms(20) ends on a 1 ms tick, so up to a tick early.
fn waits(when: u8[:]) -> i64 {
    let id = thread_spawn(late_sender, 20);
    let t0 = micros();
    let l, got = qget<Late>(500);
    let t1 = micros();
    thread_wait(id);
    let n, none = qget<Late>(0);       // a message that came after the wait
    let t2 = micros();
    let x, never = qget<Never>(50);
    let t3 = micros();
    print("@wall_clock ", when, " message ", got, " after_us ", t1 - t0, " came_late ", none,
          " timeout ", !never, " after_us ", t3 - t2);
    if got && l.ms == 20 && t1 - t0 >= 15000 && t1 - t0 < 400000 && !never && t3 - t2 >= 50000
       && t3 - t2 < 100000 {
        return 0;
    }
    return 1;
}

fn main() {
    var failed = waits("before_set");
    let set = wall_clock_set();
    print("@wall_clock set ", set);
    failed += waits("after_set");
    if failed == 0 { print("@pass"); } else { print("@FAIL ", failed); }
}
