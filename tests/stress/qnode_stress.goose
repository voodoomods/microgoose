// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 VoodooMods
//
// The queue node cache (mg_qnode.c) under load:
//   1. sizes: 2 producers each send MSGS messages of four types, whose
//      nodes are 32, 64 and 128 bytes (cached) and 136 (too big: malloc),
//      to a consumer per type on whatever core it lands, through queues
//      limited to 32 messages, so some qputs find the queue full and free
//      their node again. Every message arrives once, intact, and each
//      producer's in the order it sent them.
//   2. bursts: main sends itself messages before taking any, until the
//      cache takes no more chunks (its share of the heap, or on the
//      ESP32s its 8) and then OVER more, twice: the rest come from malloc,
//      and every message comes back intact and in order.
//   3. foreign frees: blocks the cache never gave out, some of a node's
//      size, through the cache's free while it holds nodes.
//   4. what the cache did, and on the ESP32s a check of the whole heap.
// Prints what it measured, then @pass or @FAIL. From this folder:
//   microgoose run qnode_stress.goose --target s3 --include qnode_stress.h
import mcu;

extern fn qn_stats(what: i64) -> i64;
extern fn qn_heap_ok() -> i64;
extern fn qn_foreign(rounds: i64) -> i64;

let PRODUCERS = 2;
let MSGS = 3000;          // of each type, from each producer
let LIMIT = 32;
let OVER = 100;          // messages sent past the first from malloc
let BURST_MAX = 50000;   // a cache that never stops fails here

// 16 bytes of value: a 32-byte node.
struct Small { from: i64, seq: i64 }
// 48: a 64-byte node.
struct Mid { from: i64, seq: i64, a: i64, b: i64, c: i64, d: i64 }
// 112: a 128-byte node, the largest the cache keeps.
struct Edge { from: i64, seq: i64, k0: i64, k1: i64, k2: i64, k3: i64, k4: i64, k5: i64,
              k6: i64, k7: i64, k8: i64, k9: i64, k10: i64, k11: i64 }
// 120: a 136-byte node, from malloc.
struct Huge { from: i64, seq: i64, k0: i64, k1: i64, k2: i64, k3: i64, k4: i64, k5: i64,
              k6: i64, k7: i64, k8: i64, k9: i64, k10: i64, k11: i64, k12: i64 }
struct Burst { seq: i64, c: i64 }
struct Got { count: i64, sum: i64, bad: i64, disorder: i64 }

// What a message's field i holds: a node handed out twice would mix two.
fn chk(from: i64, seq: i64, i: i64) -> i64 { return from * 1000003 + seq * 7 + i; }

fn edge(f: i64, s: i64) -> Edge {
    return Edge { from: f, seq: s, k0: chk(f, s, 0), k1: chk(f, s, 1), k2: chk(f, s, 2),
                  k3: chk(f, s, 3), k4: chk(f, s, 4), k5: chk(f, s, 5), k6: chk(f, s, 6),
                  k7: chk(f, s, 7), k8: chk(f, s, 8), k9: chk(f, s, 9), k10: chk(f, s, 10),
                  k11: chk(f, s, 11) };
}

fn huge(f: i64, s: i64) -> Huge {
    return Huge { from: f, seq: s, k0: chk(f, s, 0), k1: chk(f, s, 1), k2: chk(f, s, 2),
                  k3: chk(f, s, 3), k4: chk(f, s, 4), k5: chk(f, s, 5), k6: chk(f, s, 6),
                  k7: chk(f, s, 7), k8: chk(f, s, 8), k9: chk(f, s, 9), k10: chk(f, s, 10),
                  k11: chk(f, s, 11), k12: chk(f, s, 12) };
}

fn edge_ok(e: Edge) -> bool {
    let f = e.from;
    let s = e.seq;
    return e.k0 == chk(f, s, 0) && e.k1 == chk(f, s, 1) && e.k2 == chk(f, s, 2)
        && e.k3 == chk(f, s, 3) && e.k4 == chk(f, s, 4) && e.k5 == chk(f, s, 5)
        && e.k6 == chk(f, s, 6) && e.k7 == chk(f, s, 7) && e.k8 == chk(f, s, 8)
        && e.k9 == chk(f, s, 9) && e.k10 == chk(f, s, 10) && e.k11 == chk(f, s, 11);
}

fn huge_ok(h: Huge) -> bool {
    let f = h.from;
    let s = h.seq;
    return h.k0 == chk(f, s, 0) && h.k1 == chk(f, s, 1) && h.k2 == chk(f, s, 2)
        && h.k3 == chk(f, s, 3) && h.k4 == chk(f, s, 4) && h.k5 == chk(f, s, 5)
        && h.k6 == chk(f, s, 6) && h.k7 == chk(f, s, 7) && h.k8 == chk(f, s, 8)
        && h.k9 == chk(f, s, 9) && h.k10 == chk(f, s, 10) && h.k11 == chk(f, s, 11)
        && h.k12 == chk(f, s, 12);
}

// ---- 1. sizes -----------------------------------------------------------

thread_fn producer(f: i64) {
    for s in MSGS {
        while !qput(Small { from: f, seq: s }) { yield_now(); }
        while !qput(Mid { from: f, seq: s, a: chk(f, s, 0), b: chk(f, s, 1), c: chk(f, s, 2),
                          d: chk(f, s, 3) }) { yield_now(); }
        while !qput(edge(f, s)) { yield_now(); }
        while !qput(huge(f, s)) { yield_now(); }
    }
}

// Counts one message from producer f, sequence s, whose fields were `ok`.
fn tally(g: Got, last: i64[:], f: i64, s: i64, ok: bool) -> Got {
    var r = g;
    r.count++;
    if f < 0 || f >= PRODUCERS || !ok {
        r.bad++;
    } else {
        if s <= last[f] { r.disorder++; }
        last[f] = s;
        r.sum += s;
    }
    return r;
}

fn take_small() -> Got {
    var last: i64[2] = [-1, -1];
    var g = Got { count: 0, sum: 0, bad: 0, disorder: 0 };
    for i in PRODUCERS * MSGS {
        let m = qget<Small>();
        g = tally(g, last[..], m.from, m.seq, true);
    }
    return g;
}

thread_fn take_mid() {
    var last: i64[2] = [-1, -1];
    var g = Got { count: 0, sum: 0, bad: 0, disorder: 0 };
    for i in PRODUCERS * MSGS {
        let m = qget<Mid>();
        let ok = m.a == chk(m.from, m.seq, 0) && m.b == chk(m.from, m.seq, 1)
              && m.c == chk(m.from, m.seq, 2) && m.d == chk(m.from, m.seq, 3);
        g = tally(g, last[..], m.from, m.seq, ok);
    }
    qput(g);
}

thread_fn take_edge() {
    var last: i64[2] = [-1, -1];
    var g = Got { count: 0, sum: 0, bad: 0, disorder: 0 };
    for i in PRODUCERS * MSGS {
        let e = qget<Edge>();
        g = tally(g, last[..], e.from, e.seq, edge_ok(e));
    }
    qput(g);
}

thread_fn take_huge() {
    var last: i64[2] = [-1, -1];
    var g = Got { count: 0, sum: 0, bad: 0, disorder: 0 };
    for i in PRODUCERS * MSGS {
        let h = qget<Huge>();
        g = tally(g, last[..], h.from, h.seq, huge_ok(h));
    }
    qput(g);
}

fn report(name: u8[:], g: Got) -> i64 {
    let want = PRODUCERS * (MSGS * (MSGS - 1) / 2);
    print("@qnode sizes ", name, " count ", g.count, " want ", PRODUCERS * MSGS, " sum ", g.sum,
          " want ", want, " bad ", g.bad, " out_of_order ", g.disorder);
    if g.count == PRODUCERS * MSGS && g.sum == want && g.bad == 0 && g.disorder == 0 { return 0; }
    return 1;
}

fn sizes() -> i64 {
    qlimit<Small>(LIMIT);
    qlimit<Mid>(LIMIT);
    qlimit<Edge>(LIMIT);
    qlimit<Huge>(LIMIT);
    var ids: i64[>..] = [];
    ids.push(thread_spawn(take_mid));
    ids.push(thread_spawn(take_edge));
    ids.push(thread_spawn(take_huge));
    for p in PRODUCERS { ids.push(thread_spawn(producer, p)); }
    let small = take_small();
    // The consumers finish in any order; each one's Got says nothing of
    // which it was, so they're checked by their totals together.
    var others = Got { count: 0, sum: 0, bad: 0, disorder: 0 };
    for c in 3 {
        let o = qget<Got>();
        others.count += o.count;
        others.sum += o.sum;
        others.bad += o.bad;
        others.disorder += o.disorder;
    }
    for id in ids { thread_wait(id); }
    var failed = report("small", small);
    let want = 3 * PRODUCERS * (MSGS * (MSGS - 1) / 2);
    print("@qnode sizes mid+edge+huge count ", others.count, " want ", 3 * PRODUCERS * MSGS,
          " sum ", others.sum, " want ", want, " bad ", others.bad,
          " out_of_order ", others.disorder);
    if others.count != 3 * PRODUCERS * MSGS || others.sum != want || others.bad != 0
       || others.disorder != 0 {
        failed++;
    }
    return failed;
}

// ---- 2. bursts ----------------------------------------------------------

fn burst(round: i64) -> i64 {
    let fell0 = qn_stats(4);
    var n = 0;
    while qn_stats(4) == fell0 && n < BURST_MAX { qput(Burst { seq: n, c: chk(round, n, 0) }); n++; }
    for k in OVER { qput(Burst { seq: n, c: chk(round, n, 0) }); n++; }
    var bad = 0;
    for s in n {
        let b = qget<Burst>();
        if b.seq != s || b.c != chk(round, s, 0) { bad++; }
    }
    let fell = qn_stats(4) - fell0;
    print("@qnode burst ", round, " messages ", n, " from_malloc ", fell, " bad ", bad,
          " cache_bytes ", qn_stats(2), " free_heap ", free_heap());
    if bad == 0 && fell > 0 && fell < n && n < BURST_MAX + OVER { return 0; }
    return 1;
}

// ---- 3. foreign frees ---------------------------------------------------

fn foreign() -> i64 {
    let bad = qn_foreign(200);
    print("@qnode foreign rounds 200 bad_bytes ", bad);
    if bad == 0 { return 0; }
    return 1;
}

fn main() {
    let heap0 = free_heap();
    var failed = sizes();
    failed += burst(1);
    failed += burst(2);
    failed += foreign();
    let chunks = qn_stats(0);
    let cached = qn_stats(3);
    let large = qn_stats(5);
    print("@qnode cache chunks ", chunks, " of ", qn_stats(1), " bytes ", qn_stats(2),
          " nodes_cached ", cached, " from_malloc_full ", qn_stats(4), " from_malloc_large ", large);
    if chunks < 1 || chunks > qn_stats(1) || cached < PRODUCERS * MSGS || large < PRODUCERS * MSGS {
        failed++;
    }
    let ok = qn_heap_ok();
    print("@qnode heap free_at_start ", heap0, " free_now ", free_heap(), " check ", ok);
    if ok == 0 { failed++; }
    if failed == 0 { print("@pass"); } else { print("@FAIL ", failed); }
}
