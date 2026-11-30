// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//
// What realloc copies when it moves a block to grow it: the old block's
// bytes, and nothing from past its end. The runtime grows blocks with
// realloc (the bits it keeps for aborted workers, a task's thread-local
// array), and on the H7 the block after one can be a worker's stack, which
// begins with an MPU guard: a read past the end faults there. From this
// folder:
//   python ../../mg.py run realloc_copy.goose --target h7 --include realloc_copy.h
extern fn realloc_check() -> i32;

fn main() {
    let r = realloc_check();
    if r == 0 {
        print("@realloc_copy old_bytes_only");
        print("@pass");
    } else {
        if r == 1 { print("@realloc_copy read_past_end"); }
        if r == -1 { print("@realloc_copy lost_old_bytes"); }
        if r == -2 { print("@realloc_copy no_adjacent_blocks"); }
        print("@FAIL 1");
    }
}
