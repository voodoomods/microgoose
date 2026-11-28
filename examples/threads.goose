// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 voodoomods
// Goose threads on both ESP32-S3 cores: workers share nothing and talk
// through typed queues. Each worker sums a slice of the range and reports
// which core it ran on.
import esp;

struct Job { lo: i64, hi: i64 }          // lo < 0: stop
struct Done { lo: i64, sum: i64, core: i32 }

thread_fn worker() {
    loop {
        let job = qget<Job>();
        guard job.lo >= 0 else { break; }
        var s: i64 = 0;
        for i in job.lo..job.hi { s += i * i % 7; }
        qput(Done { job.lo, s, core_id() });
    }
}

fn main() {
    let n = 4;
    let t0 = micros();
    for i in n { thread_spawn(worker); }
    let chunk = 250000;
    for k in 8 { qput(Job { k * chunk, (k + 1) * chunk }); }
    var total: i64 = 0;
    for k in 8 {
        let d = qget<Done>();
        total += d.sum;
        print("chunk at ", d.lo, " summed on core ", d.core);
    }
    for i in n { qput(Job { -1, 0 }); }
    print("total ", total, " in ", (micros() - t0) / 1000, " ms with ", n, " workers");
}
