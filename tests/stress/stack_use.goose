// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//
// What each stack of a program holds at its fullest, for --worker-stack and
// --stack-report. Workers of five kinds run one after another: one that
// does nothing, one that builds a text and prints it, one that writes and
// reads a file, one that faults and is contained, and one that calls itself
// DEPTH deep. After each kind the program asks for the stack report, so the
// lines show what that kind added to the workers' fullest. It waits a
// moment first: thread_wait returns when a worker's code is done, and the
// worker's stacks are counted as it lets them go, just after. Built without
// --stack-report, the ESP32s still report the native stacks and the H7
// reports nothing.
//
// `@pass` if every worker did its work. With a native stack too small for
// one of them the program ends there, with the port's overflow report.
// From this folder:
//   microgoose run stack_use.goose --target s3 --stack-report
//   microgoose run stack_use.goose --target s3 --stack-report --worker-stack 4K
import std;
import os;
import mcu;

struct Done { n: i64 }

let DEPTH = 40;

var FAILS: i64 = 0;

recursive fn deeper(n: i64, acc: i64) -> i64 {
    if n == 0 { return acc; }
    let below = deeper(n - 1, acc + n);
    return below + 1;                   // not a tail call: every frame stays
}

thread_fn quiet() {}

thread_fn talker(k: i64) {
    var text: u8[>..] = [];             // on the worker's data stack
    for i in 40 { format(text, "talker ", k, " line ", i, "\n"); }
    print("@talker ", k, " built ", text.len, " bytes");
    qput(Done { n: text.len });
}

thread_fn filer() {
    var text: u8[>..] = [];
    for i in 20 { format(text, "line ", i, "\n"); }
    var back: u8[>..] = [];
    var ok = write_file("stack_use.txt", text);
    ok = ok && read_file("stack_use.txt", back) && back.len == text.len;
    var n: i64 = 0;
    if ok { n = back.len; }
    qput(Done { n });
}

thread_fn faulty(i: i64) {
    var a: i64[4] = [1, 2, 3, 4];
    a[i + 4] = 5;
}

thread_fn diver() {
    qput(Done { n: deeper(DEPTH, 0) });
}

// The report, once the worker that just ended has let its stacks go.
fn report(after: u8[]) {
    delay_ms(20);
    print("@after ", after);
    stack_report();
}

fn check(ok: bool, what: u8[]) {
    if !ok {
        FAILS += 1;
        print("@FAIL ", what);
    }
}

fn main() {
    print("@meta probe stack_use cpu_mhz ", cpu_mhz());
    thread_wait(thread_spawn(quiet));
    report("quiet");

    let t = thread_spawn(talker, 7);
    check(qget<Done>().n > 500, "the talker's text");
    thread_wait(t);
    report("talker");

    let f = thread_spawn(filer);
    check(qget<Done>().n > 100, "the filer's file");
    thread_wait(f);
    report("filer");

    var why: u8[>..] = [];
    check(!thread_wait(thread_spawn_contained(faulty, 0), why) && why.len > 0, "a contained fault");
    report("faulty");

    let d = thread_spawn(diver);
    check(qget<Done>().n == DEPTH * (DEPTH + 1) / 2 + DEPTH, "the diver's sum");
    thread_wait(d);
    report("diver");

    if FAILS == 0 { print("@pass"); }
    else { print("@fail ", FAILS); }
    print("@done");
}
