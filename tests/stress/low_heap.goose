// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//
// Does a program still work when its workers' stacks have taken nearly all
// the RAM the port lets them take? On a board with no PSRAM the port gives
// a data stack while that leaves MG_INTERNAL_FLOOR (8 KB) free
// (mg_compat.c). This spawns workers that each hold a native stack and a
// data stack, one after another, for as long as one more fits above that
// floor. Then, with what is left, it prints, passes messages through a
// queue, takes a timer's ticks, writes and reads a file and opens a UART,
// and checks each result. It lets the workers go, and the free heap must
// be back where it was, but for what the queue's node cache keeps.
//
// Before the floor (64 KB held back whatever the board), the port refused
// a data stack long before this program stops asking, and a refused data
// stack ends the program. Pins are the WROOM-32's; nothing is wired.
//   microgoose run low_heap.goose --target esp32 --include low_heap.h
import std;
import os;
import mcu;
extern fn lh_largest() -> i64;
extern fn lh_floor() -> i64;

struct Up { n: i64 }
struct Hold { n: i64 }
struct Msg { v: i64 }

let MAX_HOLDERS = 64;

var FAILS: i64 = 0;

thread_fn holder(k: i64) {
    var note: u8[>..] = [];         // on the worker's data stack
    format(note, "holder ", k);
    qput(Up { n: note.len });
    let h = qget<Hold>();
}

fn check(ok: bool, what: u8[]) {
    if !ok {
        FAILS += 1;
        print("@FAIL ", what);
    }
}

fn exercise() {
    var sum = 0;
    for i in 200 {
        qput(Msg { v: i });
        sum += qget<Msg>().v;
    }
    check(sum == 19900, "200 messages through a queue");

    let t = timer_every(1000);
    var ticks = 0;
    for i in 50 {
        if event_wait(100) == t { ticks += 1; }
    }
    timer_stop(t);
    check(t >= 1000 && ticks == 50, "50 ticks of a timer");

    var text: u8[>..] = [];
    for i in 100 { format(text, "line ", i, "\n"); }
    var back: u8[>..] = [];
    check(write_file("low_heap.txt", text), "a file written");
    check(read_file("low_heap.txt", back) && back.len == text.len, "the file read back");

    let u = uart_open(33, 32, 115200);
    check(u >= 1, "a UART opened");
    uart_close(u);
}

fn main() {
    // What the first of everything allocates and keeps, before the baseline.
    exercise();
    var id = thread_spawn(holder, 0);
    var up = qget<Up>();
    qput(Hold { n: 0 });
    thread_wait(id);
    delay_ms(20);

    let start = free_heap();
    print("@start free ", start, " largest block ", lh_largest(), " floor ", lh_floor());

    // One worker's cost, then as many as fit above the floor.
    var ids: i64[..64] = [];
    ids.push(thread_spawn(holder, 0));
    up = qget<Up>();
    let each = start - free_heap();
    print("@each worker holds ", each, " bytes");
    while ids.len < MAX_HOLDERS && free_heap() - each >= lh_floor() + 1024
          && lh_largest() >= each {
        ids.push(thread_spawn(holder, ids.len));
        up = qget<Up>();
        check(up.n >= 8, "a worker's own text");
    }
    let low = free_heap();
    print("@holding ", ids.len, " workers, free ", low, " largest block ", lh_largest());

    exercise();
    print("@exercised with free ", free_heap(), " fails ", FAILS);

    for k in ids.len { qput(Hold { n: k }); }
    for wid in ids { thread_wait(wid); }
    delay_ms(20);
    let end = free_heap();
    print("@end free ", end, " lost ", start - end);
    // but for the chunks the queue's node cache keeps (mg_qnode.c: 4 KB at most)
    check(start - end >= 0 && start - end <= 4200, "the free heap back where it started");
    print("@done workers ", ids.len, " fails ", FAILS);
}
