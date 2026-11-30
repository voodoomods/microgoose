// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//
// The runtime's mutexes and condition variables (mg_sync.c) under load,
// from workers on every core the board has:
//   1. mutual exclusion: 4 workers and main take one mutex 20,000 times
//      each, adding to a count in two steps that another holder would
//      break, and yielding while they hold it every 8th time
//   2. turns: 2 workers wake each other with a signal, then 3 with a
//      broadcast, each waiting on one condition variable for its turn
//   3. timed waits that nobody ends, on 3 tasks at once: none ends before
//      its deadline
//   4. typed queues: 3 producers, 2 consumers and main, through a queue
//      limited to 16 messages; every message arrives once, and each
//      producer's arrive in the order it sent them
//   5. timed queue waits: one that a message ends, one that times out
// Prints what it measured, then @pass or @FAIL. From this folder:
//   python ../../mg.py run sync_stress.goose --target s3 --include sync_stress.h
import mcu;

extern fn sync_reset();
extern fn sync_count() -> i64;
extern fn sync_hammer(n: i64, hold: i64) -> i64;
extern fn sync_turns(me: i64, players: i64, rounds: i64) -> i64;
extern fn sync_timed(ms: i64) -> i64;

let HAMMER_N = 20000;
let HOLD = 20;
let TURNS = 2000;
let MSGS = 3000;          // from each producer
let TIMED_N = 20;

struct Count { n: i64 }
struct Timed { early: i64, worst: i64 }
struct Msg { from: i64, seq: i64 }
struct Got { count: i64, sum: i64, disorder: i64 }
struct Late { ms: i64 }
struct Never { n: i64 }

// ---- 1. mutual exclusion ----------------------------------------------

thread_fn hammerer() {
    qput(Count { n: sync_hammer(HAMMER_N, HOLD) });
}

fn mutual_exclusion() -> i64 {
    sync_reset();
    var ids: i64[>..] = [];
    for w in 4 { ids.push(thread_spawn(hammerer)); }
    var waited = sync_hammer(HAMMER_N, HOLD);
    for w in 4 { waited += qget<Count>().n; }
    for id in ids { thread_wait(id); }
    let got = sync_count();
    print("@sync mutex count ", got, " want ", 5 * HAMMER_N, " unlocks_that_woke ", waited);
    if got == 5 * HAMMER_N { return 0; }
    return 1;
}

// ---- 2. turns -----------------------------------------------------------

thread_fn player(me: i64, players: i64) {
    qput(Count { n: sync_turns(me, players, TURNS) });
}

fn turns(players: i64) -> i64 {
    sync_reset();
    var ids: i64[>..] = [];
    for p in players { ids.push(thread_spawn(player, p, players)); }
    var again = 0;
    for p in players { again += qget<Count>().n; }
    for id in ids { thread_wait(id); }
    let got = sync_count();
    print("@sync turns players ", players, " count ", got, " want ", players * TURNS,
          " woke_not_their_turn ", again);
    if got == players * TURNS { return 0; }
    return 1;
}

// ---- 3. timed waits -----------------------------------------------------

fn timed(ms: i64) -> Timed {
    var t = Timed { early: 0, worst: 0 };
    for i in TIMED_N {
        let took = sync_timed(ms);
        if took < ms * 1000 { t.early++; print("@early ms ", ms, " took_us ", took); }
        if took - ms * 1000 > t.worst { t.worst = took - ms * 1000; }
    }
    return t;
}

thread_fn timer(ms: i64) {
    qput(timed(ms));
}

fn timed_waits() -> i64 {
    let a = thread_spawn(timer, 1);
    let b = thread_spawn(timer, 7);
    let m = timed(3);
    let x = qget<Timed>();
    let y = qget<Timed>();
    thread_wait(a);
    thread_wait(b);
    let early = m.early + x.early + y.early;
    var worst = m.worst;
    if x.worst > worst { worst = x.worst; }
    if y.worst > worst { worst = y.worst; }
    print("@sync timed waits ", 3 * TIMED_N, " early ", early, " latest_us ", worst);
    if early == 0 { return 0; }
    return 1;
}

// ---- 4. queues ----------------------------------------------------------

thread_fn producer(from: i64) {
    for i in MSGS {
        while !qput(Msg { from: from, seq: i }) { yield_now(); }
    }
}

fn take(n: i64) -> Got {
    var last: i64[3] = [-1, -1, -1];
    var g = Got { count: 0, sum: 0, disorder: 0 };
    for i in n {
        let m = qget<Msg>();
        if m.seq <= last[m.from] { g.disorder++; }
        last[m.from] = m.seq;
        g.count++;
        g.sum += m.seq;
    }
    return g;
}

thread_fn consumer() {
    qput(take(MSGS));
}

fn queues() -> i64 {
    qlimit<Msg>(16);
    var ids: i64[>..] = [];
    for c in 2 { ids.push(thread_spawn(consumer)); }
    for p in 3 { ids.push(thread_spawn(producer, p)); }
    var g = take(MSGS);
    for c in 2 {
        let o = qget<Got>();
        g.count += o.count;
        g.sum += o.sum;
        g.disorder += o.disorder;
    }
    for id in ids { thread_wait(id); }
    let want = 3 * (MSGS * (MSGS - 1) / 2);
    print("@sync queues count ", g.count, " want ", 3 * MSGS, " sum ", g.sum, " want ", want,
          " out_of_order ", g.disorder);
    if g.count == 3 * MSGS && g.sum == want && g.disorder == 0 { return 0; }
    return 1;
}

// ---- 5. timed queue waits -----------------------------------------------

thread_fn late_sender(ms: i32) {
    delay_ms(ms);
    qput(Late { ms: ms });
}

// The sender's delay_ms(20) ends on a 1 ms tick, so up to a tick early, and
// it starts before t0: the message comes after about 19 to 20 ms, which
// shows the wait was for it, well before its 1 s deadline.
fn queue_waits() -> i64 {
    let id = thread_spawn(late_sender, 20);
    let t0 = micros();
    let l, got = qget<Late>(1000);
    let t1 = micros();
    thread_wait(id);
    let t2 = micros();
    let n, none = qget<Never>(15);
    let t3 = micros();
    print("@sync qget_ms message ", got, " after_us ", t1 - t0, " timeout ", !none,
          " after_us ", t3 - t2);
    if got && l.ms == 20 && t1 - t0 >= 15000 && t1 - t0 < 500000 && !none && n.n == 0
       && t3 - t2 >= 15000 {
        return 0;
    }
    return 1;
}

fn main() {
    var failed = mutual_exclusion();
    failed += turns(2);
    failed += turns(3);
    failed += timed_waits();
    failed += queues();
    failed += queue_waits();
    if failed == 0 { print("@pass"); } else { print("@FAIL ", failed); }
}
