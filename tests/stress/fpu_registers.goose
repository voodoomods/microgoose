// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//
// The FPU registers where a hard-float build (the H7's) depends on them:
//   1. setjmp and longjmp keep d8-d15 (fpu_registers.h checks the pair)
//   2. two tasks computing in floating point, switched every 1 ms tick,
//      get the results one task gets alone: each task's FPU registers
//      survive the switches
//   3. a worker that was computing in floats and aborts, again and again,
//      leaves the next worker's results right
// From this folder:
//   python ../../mg.py run fpu_registers.goose --target h7 --include fpu_registers.h
import mcu;

extern fn fpu_jump_check() -> i32;

struct Part { total: i64 }

fn mandel(w: i64, h: i64, maxit: i64) -> i64 {
    var total = 0;
    for py in h {
        let cy = -1.0 + 2.0 * py / h;
        for px in w {
            let cx = -2.0 + 3.0 * px / w;
            var x = 0.0;
            var y = 0.0;
            var i = 0;
            while i < maxit && x * x + y * y <= 4.0 {
                let nx = x * x - y * y + cx;
                y = 2.0 * x * y + cy;
                x = nx;
                i++;
            }
            total += i;
        }
    }
    return total;
}

thread_fn mandel_worker() {
    qput(Part { total: mandel(64, 48, 256) });
}

// Computes in floats, then aborts on an array access: a bug, contained.
thread_fn float_then_fault(i: i64) {
    var s = 0.0;
    for k in 1000 { s = s * 0.5 + k; }
    var a: i64[4] = [1, 2, 3, 4];
    a[i + 4] = 5;
    if s < 0.0 { print("unreachable"); }
}

fn main() {
    let jump = fpu_jump_check();
    print("@fpu_jump ", jump);    // 0: kept; -1: no FPU registers in this build

    let want = mandel(64, 48, 256);
    print("@mandel_alone ", want);
    var wrong = 0;
    for round in 10 {
        let id = thread_spawn(mandel_worker);
        let mine = mandel(64, 48, 256);
        let theirs = qget<Part>().total;
        thread_wait(id);
        if mine != want || theirs != want { wrong++; }
    }
    print("@switched_rounds 10 wrong ", wrong);

    var after = 0;
    for round in 50 {
        var why: u8[>..] = [];
        if thread_wait(thread_spawn_contained(float_then_fault, 0), why) || why.len == 0 { after++; }
        let id = thread_spawn(mandel_worker);
        if qget<Part>().total != want { after++; }
        thread_wait(id);
    }
    print("@aborts_then_floats 50 wrong ", after);
    if jump <= 0 && wrong == 0 && after == 0 { print("@pass"); } else { print("@FAIL"); }
}
