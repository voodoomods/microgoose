// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//
// How much memory is still held by the worker before when the next one is
// spawned? Spawns an empty worker and waits for it, again and again, as the
// benchmarks' spawn_wait does, and prints the free heap just before each
// spawn whenever it is lower than ever before. A 16 KB global gives the
// workers the same globals copy as the benchmark suite's.
import mcu;

var ballast: u8[16384] = [0; 16384];

thread_fn noop() {}

fn main() {
    ballast[0] = 1;
    let start = free_heap();
    print("@start free ", start);
    var low = start;
    for i in 1000 {
        let f = free_heap();
        if f < low {
            low = f;
            print("@low spawn ", i, " free ", f, " below_start ", start - f);
        }
        thread_wait(thread_spawn(noop));
    }
    print("@end free ", free_heap(), " lowest ", low, " below_start ", start - low);
    print("@done");
}
