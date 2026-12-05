// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//
// Does a worker still see the globals it uses, and only its own copy of
// them, when its copy holds just the part it uses? MicroGoose gives a
// worker the bytes from its first used global to its last (own_globals in
// core.py), not the whole struct. Each worker here uses a different part:
// none, the first scalar, the first and the last, an array in the middle, a
// global with a data stack of its own, the two ends, and one that spawns a
// worker of its own. Each sends what it read and wrote back to main, which
// checks the values and that its own globals never changed. The rounds
// repeat, 800 spawns in all, and after the first round the free heap must
// end where it started, but for what the runtime's pools keep.
import mcu;

var PAD0: u8[3000] = [1; 3000];
var COUNT: i64 = 7;
var BIG: i32[1024] = [5; 1024];
var MID: i64 = 11;
var NAME: u8[>..] = [];
var PAD1: u8[5000] = [2; 5000];
var LAST: i64 = 99;

let ROUNDS = 100;

struct Res { who: i64, a: i64, b: i64 }

var FAILS: i64 = 0;

fn bump() -> i64 {
    COUNT += 1;
    return COUNT;
}

thread_fn uses_none(k: i64) {
    qput(Res { who: 0, a: k * 2, b: 0 });
}

thread_fn uses_first() {
    let a = bump();
    qput(Res { who: 1, a: a, b: COUNT });
}

thread_fn uses_ends(k: i64) {
    LAST += COUNT;
    qput(Res { who: 2, a: LAST, b: k });
}

thread_fn uses_array(k: i64) {
    var sum = 0;
    for i in 1024 {
        BIG[i] += i as i32;
        sum += BIG[i];
    }
    qput(Res { who: 3, a: sum, b: BIG[k] });
}

thread_fn uses_dynamic() {
    NAME.push('d');
    var sum = 0;
    for ch in NAME { sum += ch; }
    qput(Res { who: 4, a: sum, b: NAME.len });
}

thread_fn uses_pads() {
    var sum = 0;
    for i in 3000 { sum += PAD0[i]; }
    for i in 5000 { sum += PAD1[i]; }
    PAD0[0] = 9;
    PAD1[4999] = 9;
    qput(Res { who: 5, a: sum, b: PAD0[0] + PAD1[4999] });
}

thread_fn spawner() {
    MID += 1;
    LAST = 1000;
    thread_wait(thread_spawn(uses_ends, 3));
    qput(Res { who: 6, a: MID, b: LAST });
}

fn expect(name: u8[], r: Res, who: i64, a: i64, b: i64) {
    if r.who != who || r.a != a || r.b != b {
        FAILS += 1;
        print("@FAIL ", name, " got who ", r.who, " a ", r.a, " b ", r.b,
              " want who ", who, " a ", a, " b ", b);
    }
}

fn mine(round: i64) {
    var ok = COUNT == 7 && MID == 11 && LAST == 99 && NAME.len == 3;
    ok = ok && PAD0[0] == 1 && PAD0[2999] == 1 && PAD1[0] == 2 && PAD1[4999] == 2;
    for i in 1024 { ok = ok && BIG[i] == 5; }
    if !ok {
        FAILS += 1;
        print("@FAIL main's globals changed in round ", round);
    }
}

fn one_round(n: i64) {
    var id = thread_spawn(uses_none, 21);
    expect("uses_none", qget<Res>(), 0, 42, 0);
    thread_wait(id);
    id = thread_spawn(uses_first);
    expect("uses_first", qget<Res>(), 1, 8, 8);
    thread_wait(id);
    id = thread_spawn(uses_ends, 4);
    expect("uses_ends", qget<Res>(), 2, 106, 4);
    thread_wait(id);
    id = thread_spawn(uses_array, 10);
    expect("uses_array", qget<Res>(), 3, 528896, 15);
    thread_wait(id);
    id = thread_spawn(uses_dynamic);
    expect("uses_dynamic", qget<Res>(), 4, 394, 4);
    thread_wait(id);
    id = thread_spawn(uses_pads);
    expect("uses_pads", qget<Res>(), 5, 13000, 18);
    thread_wait(id);
    id = thread_spawn(spawner);
    expect("spawner's worker", qget<Res>(), 2, 1007, 3);
    expect("spawner", qget<Res>(), 6, 12, 1000);
    thread_wait(id);
    mine(n);
}

fn main() {
    NAME.append("abc");
    // The first round makes the allocations that stay: the queue's nodes
    // and the runtime's locks. A finished worker's native stack can be
    // freed after thread_wait returns, hence the waits. On an ESP32 with
    // PSRAM (the S3) a finished worker's thread can stay parked for the next
    // spawn for up to a second, holding its native stack (mg_compat.c), so
    // they last longer.
    one_round(0);
    delay_ms(1200);
    let start = free_heap();
    print("@start free ", start);
    for n in ROUNDS { one_round(n + 1); }
    delay_ms(1200);
    let end = free_heap();
    print("@end free ", end, " lost ", start - end);
    // The runtime's pools may grow as the rounds go: the queue's node cache
    // by a chunk (mg_qnode.c: 512 bytes, 8 at most, on the ESP32s; on one
    // core the chunks double, but here no more than two messages wait at
    // once), and a semaphore of 96 bytes for each wait going on at once
    // (mg_sync.c). A leak of 6 bytes a spawn would pass that.
    if start - end < 0 || start - end > 4200 {
        FAILS += 1;
        print("@FAIL the free heap ended ", start - end, " bytes lower");
    }
    print("@done rounds ", ROUNDS, " fails ", FAILS);
}
