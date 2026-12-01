// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//
// What a round trip through queues costs, and what it's made of. Each
// round trip is a Ping put by main and a Pong put back by a worker, as in
// the bench's pingpong (bench/goose/bench.goose); 20 not counted, then
// 1,000. Twice (`round 0`, `round 1`):
//   1. goose_bench: the bench's own loop, timed with micros().
//   2. goose: the same, timed with the cycle counter, with the qput and
//      the wait for the Pong (qget) apart.
//   3. goose_cores: the same, with a worker that counts the rounds it ran
//      on each core.
//   4. c: the round trip in C (pingpong_costs.h) through FreeRTOS queues
//      (mode 0, as bench.c), task notifications (1), mailboxes under
//      mg_sync's mutex and condition variable (2), binary semaphores (3),
//      and the value in a task notification (4), with the task unpinned
//      (where 0), on main's core (1) and on the other core (2).
//   5. The pieces on one thread, each 2,000 times: qput and qget, and in C
//      a critical section, a task notification to itself, a FreeRTOS
//      queue's send and receive, a mailbox's put and get, a queue node
//      allocated and freed, a compare-and-swap (as mg_sync's, and inline),
//      interrupts masked, a binary semaphore given to itself and taken,
//      and one made in static memory and deleted.
// Times in nanoseconds. From this folder:
//   python ../../mg.py run pingpong_costs.goose --target s3 --include pingpong_costs.h
import mcu;
extern fn pp_board() -> i32;
extern fn pp_cores() -> i32;
extern fn pp_core_id() -> i32;
extern fn pp_cyc() -> i64;
extern fn pp_reset();
extern fn pp_span(k: i64, t0: i64, t1: i64);
extern fn pp_put_ns(k: i64, ns: i64);
extern fn pp_count(k: i64) -> i64;
extern fn pp_pct(k: i64, p: i64) -> i64;
extern fn pp_mean(k: i64) -> i64;
extern fn pp_c_rounds(mode: i64, w: i64, warm: i64, n: i64) -> i32;
extern fn pp_hit(core: i64) -> i64;
extern fn pp_failures() -> i64;
extern fn pp_enter_exit(n: i64);
extern fn pp_notify_self(n: i64);
extern fn pp_xqueue_self(n: i64);
extern fn pp_box_self(n: i64);
extern fn pp_have_qnode() -> i32;
extern fn pp_qnode(n: i64);
extern fn pp_cas(n: i64);
extern fn pp_cas_inline(n: i64);
extern fn pp_cas_count() -> i64;
extern fn pp_mask(n: i64);
extern fn pp_sem_self(n: i64);
extern fn pp_sem_static(n: i64);
extern fn pp_loop(n: i64);

struct Ready { core: i32 }
struct Ping { k: i64 }
struct Pong { k: i64 }
struct Cores { c0: i64, c1: i64 }

let WARM = 20;
let N = 1000;
let REPS = 2000;

var wrong = 0;

// The bench's worker.
thread_fn ponger() {
    qput(Ready { core: core_id() });
    loop { let p = qget<Ping>(); guard p.k >= 0 else { break; }; qput(Pong { k: p.k }); }
}

// The same, counting the counted rounds it ran on each core.
thread_fn ponger_cores() {
    qput(Ready { core: core_id() });
    var c0 = 0;
    var c1 = 0;
    loop {
        let p = qget<Ping>();
        guard p.k >= 0 else { break; };
        if p.k >= WARM { if core_id() == 0 { c0++; } else { c1++; } }
        qput(Pong { k: p.k });
    }
    qput(Cores { c0: c0, c1: c1 });
}

fn report(name: u8[:], round: i64, mode: i64, w: i64) {
    print("@rt ", name, " round ", round, " mode ", mode, " where ", w, " n ", pp_count(0),
          " p10 ", pp_pct(0, 10), " median ", pp_pct(0, 50), " p90 ", pp_pct(0, 90),
          " max ", pp_pct(0, 100), " mean ", pp_mean(0));
    if pp_count(1) > 0 {
        print("@part ", name, " round ", round, " mode ", mode, " where ", w,
              " send_median ", pp_pct(1, 50), " send_mean ", pp_mean(1),
              " wait_median ", pp_pct(2, 50), " wait_mean ", pp_mean(2));
    }
}

fn goose_bench(round: i64) {
    pp_reset();
    let id = thread_spawn(ponger);
    let core = qget<Ready>().core;
    for r in WARM + N {
        let t0 = micros();
        qput(Ping { k: r });
        let p = qget<Pong>();
        let dt = micros() - t0;
        if p.k != r { wrong++; }
        if r >= WARM { pp_put_ns(0, dt * 1000); }
    }
    qput(Ping { k: -1 });
    thread_wait(id);
    report("goose_bench", round, -1, -1);
    print("@core goose_bench round ", round, " worker_at_ready ", core, " main ", core_id());
}

fn goose(round: i64) {
    pp_reset();
    let id = thread_spawn(ponger);
    let core = qget<Ready>().core;
    for r in WARM + N {
        let t0 = pp_cyc();
        qput(Ping { k: r });
        let t1 = pp_cyc();
        let p = qget<Pong>();
        let t2 = pp_cyc();
        if p.k != r { wrong++; }
        if r >= WARM {
            pp_span(0, t0, t2);
            pp_span(1, t0, t1);
            pp_span(2, t1, t2);
        }
    }
    qput(Ping { k: -1 });
    thread_wait(id);
    report("goose", round, -1, -1);
    print("@core goose round ", round, " worker_at_ready ", core, " main ", core_id());
}

fn goose_cores(round: i64) {
    pp_reset();
    let id = thread_spawn(ponger_cores);
    let core = qget<Ready>().core;
    for r in WARM + N {
        let t0 = pp_cyc();
        qput(Ping { k: r });
        let p = qget<Pong>();
        let t2 = pp_cyc();
        if p.k != r { wrong++; }
        if r >= WARM { pp_span(0, t0, t2); }
    }
    qput(Ping { k: -1 });
    let c = qget<Cores>();
    thread_wait(id);
    report("goose_cores", round, -1, -1);
    print("@core goose_cores round ", round, " worker_at_ready ", core, " main ", core_id(),
          " rounds_core0 ", c.c0, " rounds_core1 ", c.c1);
}

fn c_rounds(round: i64, mode: i64, w: i64) {
    if pp_c_rounds(mode, w, WARM, N) != 0 { return; }
    report("c", round, mode, w);
    print("@core c round ", round, " mode ", mode, " where ", w, " main ", core_id(),
          " rounds_core0 ", pp_hit(0), " rounds_core1 ", pp_hit(1));
}

fn per(name: u8[:], round: i64, t: i64, n: i64) {
    print("@piece ", name, " round ", round, " ns_per ", t * 1000 / n);
}

fn pieces(round: i64) {
    var t0 = micros();
    pp_loop(REPS); per("c_loop", round, micros() - t0, REPS);
    t0 = micros();
    for i in REPS { qput(Ping { k: i }); let p = qget<Ping>(); if p.k != i { wrong++; } }
    per("goose_qput_qget", round, micros() - t0, REPS);
    t0 = micros(); pp_enter_exit(REPS); per("critical_enter_exit", round, micros() - t0, REPS);
    t0 = micros(); pp_notify_self(REPS); per("notify_give_take_self", round, micros() - t0, REPS);
    t0 = micros(); pp_xqueue_self(REPS); per("xqueue_send_receive", round, micros() - t0, REPS);
    t0 = micros(); pp_box_self(REPS); per("mg_box_put_get", round, micros() - t0, REPS);
    if pp_have_qnode() == 1 {
        t0 = micros(); pp_qnode(REPS); per("qnode_alloc_free", round, micros() - t0, REPS);
    }
    let c0 = pp_cas_count();
    t0 = micros(); pp_cas(REPS); per("cas", round, micros() - t0, REPS);
    t0 = micros(); pp_cas_inline(REPS); per("cas_inline", round, micros() - t0, REPS);
    if pp_cas_count() - c0 != 2 * REPS { wrong++; }
    t0 = micros(); pp_mask(REPS); per("mask_unmask", round, micros() - t0, REPS);
    t0 = micros(); pp_sem_self(REPS); per("sem_give_take_self", round, micros() - t0, REPS);
    t0 = micros(); pp_sem_static(REPS); per("sem_static_create_delete", round, micros() - t0, REPS);
}

fn main() {
    print("@pp board ", pp_board(), " cores ", pp_cores(), " main_core ", core_id(),
          " modes 0 xqueue 1 notify 2 mg 3 sem 4 notify_value; where 0 unpinned 1 main_core 2 other_core");
    for round in 2 {
        goose_bench(round);
        goose(round);
        goose_cores(round);
        for mode in 5 {
            for w in 3 { c_rounds(round, mode, w); }
        }
        pieces(round);
    }
    print("@pp wrong ", wrong, " failures ", pp_failures());
    if wrong == 0 && pp_failures() == 0 { print("@pass"); } else { print("@FAIL"); }
}
