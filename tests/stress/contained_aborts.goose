// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//
// Contained aborts, one after another: the faults group of
// bench/goose/bench.goose, 3,000 times instead of 20. On the Pico 2 W an
// abort's message is allocated by the dying worker while other tasks run,
// and the SDK's mutex round malloc ended the program there with a FreeRTOS
// assertion (event_groups.c) in some boots. Ends with "caught 3000 of 3000".
//   microgoose run tests/stress/contained_aborts.goose --target pico2w --seconds 60
import mcu;

thread_fn faulty(i: i64) {
    var a: i64[4] = [1, 2, 3, 4];
    a[i + 4] = 5;
}

fn main() {
    var caught = 0;
    let start = free_heap();
    for r in 3000 {
        var why: u8[>..] = [];
        let ok = thread_wait(thread_spawn_contained(faulty, r), why);
        if !ok && why.len > 0 { caught++; }
        if r % 500 == 0 { print("at ", r, " caught ", caught, ", free heap ", free_heap()); }
    }
    print("free heap ", start, " at the start, ", free_heap(), " at the end");
    print("caught ", caught, " of 3000");
}
