// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//
// What contained aborts leave behind. The runtime keeps a bit per worker id
// for each contained worker that aborted, so thread_wait can still answer
// for it, and the abort's message until a wait takes it. This measures the
// free heap around both, to see what grows with what:
//   1. one abort after many ordinary workers (the bit array is sized by id)
//   2. aborts that are waited for, again and again (should not grow)
//   3. aborts nobody waits for (their messages stay)
//   4. aborts waited for without asking for the message
import mcu;

thread_fn noop() {}

thread_fn faulty(i: i64) {
    var a: i64[4] = [1, 2, 3, 4];
    a[i + 4] = 5;
}

fn spawn_plain(n: i64) {
    for i in n { thread_wait(thread_spawn(noop)); }
}

fn abort_waited() -> bool {
    var why: u8[>..] = [];
    return !thread_wait(thread_spawn_contained(faulty, 0), why) && why.len > 0;
}

fn main() {
    // settle: the first spawn and abort set up what every later one reuses
    spawn_plain(2);
    abort_waited();
    let h0 = free_heap();
    print("@heap settled ", h0);

    // 1. ids grow with ordinary workers; then one abort
    for round in 4 {
        spawn_plain(4000);
        let before = free_heap();
        abort_waited();
        let after = free_heap();
        print("@abort_after_ids round ", round, " ids_so_far ", (round + 1) * 4000,
              " heap_before ", before, " cost ", before - after);
    }

    // 2. many aborts, each waited for
    let h1 = free_heap();
    for i in 200 { abort_waited(); }
    print("@waited_aborts 200 heap_delta ", free_heap() - h1);

    // 3. aborts nobody waits for
    let h2 = free_heap();
    for i in 50 { thread_spawn_contained(faulty, 0); delay_ms(5); }   // one at a time
    spawn_plain(2);            // let them finish and be reaped
    print("@unwaited_aborts 50 heap_delta ", free_heap() - h2);

    // 4. aborts waited for, but not asked for their message
    let h3 = free_heap();
    for i in 50 { thread_wait(thread_spawn_contained(faulty, 0)); }
    print("@plain_waited_aborts 50 heap_delta ", free_heap() - h3);
    print("@done");
}
