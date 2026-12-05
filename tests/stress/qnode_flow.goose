// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//
// Where queue_2000's nodes come from with the queue node cache
// (mg_qnode.c): a worker sends main 2,000 messages, as the benchmark's
// queue_2000 does, 17 times. For each run it prints the time, and how
// many nodes came from the cache and how many from malloc because the
// cache was full. Uses qnode_stress.h for the counters. From this folder:
//   microgoose run qnode_flow.goose --target s3 --include qnode_stress.h
import mcu;

extern fn qn_stats(what: i64) -> i64;

let MSGS = 2000;
let RUNS = 17;

struct Ready { core: i32 }
struct Go { n: i64 }
struct Msg { seq: i64, v: i64 }

thread_fn producer() {
    qput(Ready { core: core_id() });
    let g = qget<Go>();
    for i in g.n { qput(Msg { seq: i, v: i * 3 }); }
}

fn main() {
    for r in RUNS {
        let id = thread_spawn(producer);
        let core = qget<Ready>().core;
        let cached0 = qn_stats(3);
        let full0 = qn_stats(4);
        let t0 = micros();
        qput(Go { n: MSGS });
        var sum = 0;
        for i in MSGS { sum += qget<Msg>().v; }
        let dt = micros() - t0;
        thread_wait(id);
        print("@flow run ", r, " us ", dt, " worker_core ", core, " main_core ", core_id(),
              " sum ", sum, " cached ", qn_stats(3) - cached0, " from_malloc_full ",
              qn_stats(4) - full0, " chunks ", qn_stats(0),
              " bytes ", qn_stats(2));
    }
    print("@done");
}
