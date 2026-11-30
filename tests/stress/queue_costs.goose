// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//
// What a queue message costs, and what it's made of: a mutex taken and
// given back, a signal with nobody waiting, a 32-byte malloc and free;
// then qput and qget on one thread, and a message from a worker to main,
// as queue_2000 sends them. Each n times, twice. Builds with and without
// mg_sync.c (queue_costs.h). From this folder:
//   python ../../mg.py run queue_costs.goose --target s3 --include queue_costs.h
import mcu;
extern fn qp_malloc_free(n: i64);
extern fn qp_mutex(n: i64);
extern fn qp_signal(n: i64);
extern fn qp_loop(n: i64);
extern fn qm_mutex(n: i64);
extern fn qm_signal(n: i64);
extern fn qm_have() -> i32;

struct Msg { seq: i64, v: i64 }
struct Go { n: i64 }
struct Ready { core: i32 }

thread_fn producer() {
    qput(Ready { core: core_id() });
    let g = qget<Go>();
    for i in g.n { qput(Msg { seq: i, v: i * 3 }); }
}

fn per(name: u8[:], t: i64, n: i64) {
    print("@prof ", name, " ns_per ", t * 1000 / n);
}

fn main() {
    let n = 2000;
    for r in 2 {
        var t0 = micros();
        qp_loop(n); per("c_loop", micros() - t0, n);
        t0 = micros(); qp_malloc_free(n); per("malloc_free_32", micros() - t0, n);
        t0 = micros(); qp_mutex(n); per("mutex_lock_unlock", micros() - t0, n);
        t0 = micros(); qp_signal(n); per("cond_signal_nobody", micros() - t0, n);
        if qm_have() == 1 {
            t0 = micros(); qm_mutex(n); per("mg_mutex_lock_unlock", micros() - t0, n);
            t0 = micros(); qm_signal(n); per("mg_cond_signal_nobody", micros() - t0, n);
        }
        // the queue on one thread: put 2000, then take 2000
        t0 = micros();
        for i in n { qput(Msg { seq: i, v: i * 3 }); }
        let tput = micros() - t0;
        t0 = micros();
        var sum = 0;
        for i in n { sum += qget<Msg>().v; }
        let tget = micros() - t0;
        per("qput_same_thread", tput, n);
        per("qget_same_thread", tget, n);
        // across threads, as queue_2000
        let id = thread_spawn(producer);
        let core = qget<Ready>().core;
        t0 = micros();
        qput(Go { n: n });
        var s2 = 0;
        for i in n { s2 += qget<Msg>().v; }
        let tx = micros() - t0;
        thread_wait(id);
        per("queue_cross_thread", tx, n);
        print("@prof cores worker ", core, " main ", core_id(), " sums ", sum, " ", s2);
    }
}
