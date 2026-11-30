// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//
// What a queue node's malloc and free cost, and what they're made of:
// malloc and free of 32 bytes one at a time and in bursts of 500, the
// lock each takes, ESP-IDF's heap_caps_malloc called directly, a free
// list under the board's cheapest lock, and, where the build has it, the
// queue node cache's alloc and free (mg_qnode.c). Each n times, twice,
// with a worker alive (as when a queue has a producer) and without.
// From this folder:
//   python ../../mg.py run alloc_costs.goose --target s3 --include alloc_costs.h
import mcu;
extern fn ac_board() -> i32;
extern fn ac_loop(n: i64);
extern fn ac_pair(n: i64);
extern fn ac_burst_malloc();
extern fn ac_burst_free();
extern fn ac_caps_pair(n: i64);
extern fn ac_lock_pair(n: i64);
extern fn ac_pool_init();
extern fn ac_list_pair(n: i64);
extern fn ac_internal_free() -> i64;
extern fn ac_mh_pair(n: i64);
extern fn ac_cas_pair(n: i64);
extern fn ac_mask_pair(n: i64);
extern fn ac_stack_init();
extern fn ac_stack_pair(n: i64);
extern fn ac_internal_largest() -> i64;
extern fn ac_has_qnode() -> i32;
extern fn ac_qnode_pair(n: i64);

struct Stop { why: i64 }
struct Done { n: i64 }

// A worker that only waits, so the scheduler has two Goose tasks.
thread_fn idle_worker() {
    let s = qget<Stop>();
    qput(Done { n: s.why });
}

fn per(name: u8[:], t: i64, n: i64) {
    print("@prof ", name, " ns_per ", t * 1000 / n);
}

fn round(label: u8[:]) {
    let n = 2000;
    print("@round ", label);
    var t0 = micros();
    ac_loop(n); per("c_loop", micros() - t0, n);
    t0 = micros(); ac_pair(n); per("malloc_free_32", micros() - t0, n);
    var tm = 0;
    var tf = 0;
    for k in 4 {
        t0 = micros(); ac_burst_malloc(); tm += micros() - t0;
        t0 = micros(); ac_burst_free(); tf += micros() - t0;
    }
    per("burst_malloc_32", tm, n);
    per("burst_free_32", tf, n);
    if ac_board() == 1 {
        t0 = micros(); ac_caps_pair(n); per("heap_caps_malloc_free_32", micros() - t0, n);
        t0 = micros(); ac_mh_pair(n); per("multi_heap_malloc_free_32", micros() - t0, n);
    }
    t0 = micros(); ac_lock_pair(n); per("alloc_lock_pair", micros() - t0, n);
    t0 = micros(); ac_mask_pair(n); per("irq_mask_pair", micros() - t0, n);
    t0 = micros(); ac_cas_pair(n); per("cas_pair", micros() - t0, n);
    ac_pool_init();
    t0 = micros(); ac_list_pair(n); per("free_list_pop_push", micros() - t0, n);
    ac_stack_init();
    t0 = micros(); ac_stack_pair(n); per("cas_stack_pop_push", micros() - t0, n);
    if ac_has_qnode() == 1 {
        t0 = micros(); ac_qnode_pair(n); per("qnode_alloc_free_32", micros() - t0, n);
    }
}

fn main() {
    print("@heap internal_free ", ac_internal_free(), " largest ", ac_internal_largest());
    for r in 2 { round("alone"); }
    let w = thread_spawn(idle_worker);
    for r in 2 { round("worker_alive"); }
    qput(Stop { why: 1 });
    qget<Done>();
    thread_wait(w);
    print("@done");
}
