// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//
// Does one refused data stack shrink every later one? When the platform
// refuses a data stack region, the runtime retries at half the size and
// keeps that size for every region after (gs_reserve_region). Here a
// worker with a 12000-byte array runs, then workers are held until memory
// is nearly gone and one more is started, then all are released and the
// first worker runs again with the memory back.
//
// What it shows on MicroGoose: the last spawn ends the program with
// "cannot reserve data stack address space". Halving stops at
// GS_REGION_MIN (1 MB), and MicroGoose's data stacks are 16 KB, so the
// first refusal is fatal and no region ever shrinks. The ESP32s can run out
// at a worker's native stack first and end with "cannot create thread": the
// S3, whose free_heap() counts PSRAM that a native stack can't use, and the
// WROOM-32 since it gives data stacks all but 8 KB (MG_INTERNAL_FLOOR).
import mcu;

struct Hold { k: i64 }
struct Up { n: i64 }

thread_fn holder(i: i64) {
    var a: u8[12000] = [0; 12000];    // big enough to go on its data stacks
    a[i % 12000] = 1;
    qput(Up { n: a[i % 12000] });
    let h = qget<Hold>();
}

thread_fn small() {                   // a native stack, no data stack
    qput(Up { n: 0 });
    let h = qget<Hold>();
}

thread_fn big() {
    var a: u8[12000] = [0; 12000];
    a[11999] = 7;
    qput(Up { n: a[11999] });
}

fn main() {
    thread_wait(thread_spawn(big));
    print("@big_before ", qget<Up>().n, " free ", free_heap());
    var ids: i64[>..] = [];
    // Each of these workers holds about 49 KB: a 16 KB native stack and two
    // 16 KB data stacks.
    while free_heap() >= 75000 {
        ids.push(thread_spawn(holder, ids.len));
        qget<Up>();
    }
    // Then workers of about 17 KB, to leave 31 to 48 KB free.
    while free_heap() >= 48000 {
        ids.push(thread_spawn(small));
        qget<Up>();
    }
    print("@held ", ids.len, " free ", free_heap());
    // One more, where its native stack fits but its two data stacks don't.
    if free_heap() > 25000 {
        ids.push(thread_spawn(holder, ids.len));
        qget<Up>();
        print("@squeezed one more, free ", free_heap());
    }
    for id in ids { qput(Hold { k: 0 }); }
    for id in ids { thread_wait(id); }
    print("@released free ", free_heap());
    thread_wait(thread_spawn(big));
    print("@big_after ", qget<Up>().n, " free ", free_heap());
    print("@done");
}
