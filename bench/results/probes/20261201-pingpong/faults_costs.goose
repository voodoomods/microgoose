// EXPERIMENT ONLY: the suite's fault_contained (bench/goose/bench.goose) and
// spawn_wait, each spawn and wait timed apart in cycles on main, with
// mg_sync's counters (count3.py) per section.
//   plain:     thread_spawn(noop), then thread_wait   (spawn_wait)
//   contained: thread_spawn_contained(noop), then thread_wait with a message
//   fault:     thread_spawn_contained(faulty, r), then the same (fault_contained)
import mcu;
extern fn tc_dbg(i: i64) -> i64;
extern fn tc_reset();
extern fn tc_cyc() -> i64;

struct Part { total: i64 }

let WARMUP = 5;
let N = 50;

thread_fn noop() {}

thread_fn faulty(i: i64) {
    var a: i64[4] = [1, 2, 3, 4];
    a[i + 4] = 5;
    qput(Part { total: a[0] });
}

fn counters(name: u8[:], round: i64) {
    print("@dbg ", name, " round ", round, " per ", N, " lock_slow ", tc_dbg(0), " lock_sleeps ", tc_dbg(1),
          " cond_waits ", tc_dbg(2), " gives ", tc_dbg(3), " mutex_gives ", tc_dbg(4),
          " enter_spins ", tc_dbg(5), " sleep_cycles ", tc_dbg(6), " sleeps ", tc_dbg(7));
}

// min, mean and max in ns, from cycles at mhz
fn show(name: u8[:], part: u8[:], round: i64, c: i64[:], mhz: i64) {
    var lo = c[0];
    var hi = c[0];
    var tot = 0;
    for v in c { tot += v; if v < lo { lo = v; } if v > hi { hi = v; } }
    print("@f ", name, " ", part, " round ", round, " min ", lo * 1000 / mhz, " mean ",
          tot * 1000 / mhz / N, " max ", hi * 1000 / mhz);
}

fn section(kind: i64, name: u8[:], round: i64, mhz: i64) -> i64 {
    var sp: i64[N] = [0; N];
    var wt: i64[N] = [0; N];
    var all: i64[N] = [0; N];
    var caught = 0;
    for r in WARMUP + N {
        if r == WARMUP { tc_reset(); }
        var why: u8[>..] = [];
        let c0 = tc_cyc();
        var id: i64 = 0;
        if kind == 0 { id = thread_spawn(noop); }
        else if kind == 1 { id = thread_spawn_contained(noop); }
        else { id = thread_spawn_contained(faulty, r); }
        let c1 = tc_cyc();
        var ok = true;
        if kind == 0 { thread_wait(id); } else { ok = thread_wait(id, why); }
        let c2 = tc_cyc();
        if !ok && why.len > 0 { caught++; }
        if r >= WARMUP {
            sp[r - WARMUP] = c1 - c0;
            wt[r - WARMUP] = c2 - c1;
            all[r - WARMUP] = c2 - c0;
        }
    }
    counters(name, round);
    show(name, "spawn", round, sp[..], mhz);
    show(name, "wait", round, wt[..], mhz);
    show(name, "all", round, all[..], mhz);
    return caught;
}

fn main() {
    let mhz = cpu_mhz();
    print("@meta main_core ", core_id(), " cpu_mhz ", mhz);
    var caught = 0;
    for round in 3 {
        section(0, "plain", round, mhz);
        section(1, "contained", round, mhz);
        caught += section(2, "fault", round, mhz);
    }
    print("@check caught ", caught, " want ", 3 * (WARMUP + N));
    if caught == 3 * (WARMUP + N) { print("@pass"); }
}
