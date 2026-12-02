# The H7's clock, 2026-12-02

The probe, stress programs and conformance run behind
[Optimizations, section 7](../../../../docs/benchmarks/optimizations.md#7-the-h7s-clock).
Each log is one run, named `<program>-<board>-<build>.log`, where
`esp32` is the WROOM-32. The home folder is shown as `~`, and the boards'
MAC addresses, from the upload's output, as `xx:xx:xx:xx:xx:xx`.

| build | commit | built from |
|---|---|---|
| `main` | `365c0d6` | worktree `clock-main` |
| `after` | `6df7348`, the change | worktree `clock-work` |

The two worktree paths have the same length, which `abort_records`'
numbers depend on. Both builds of `clock_costs` were built from
`clock-work`'s `tests/stress`, each with its own worktree's MicroGoose.
The change is in the H7's port only, so the ESP32s ran the probe once, on
main. The H7's conformance ran in Renode (`--emulate`), which doesn't
model the cycle counter: the clock stands still there.

The programs:

- `tests/stress/clock_costs.goose` and `clock_costs.h` (new): 1,000
  reads of the clock, 15 times after 2 not counted, in three rounds, timed
  with the cycle counter (`@c`: the fastest, the median and the slowest
  1,000 reads, in cycles and in ns), and the suite's own `clock_1000`
  loop (`@b`, in µs). `clock_costs.h`'s comment lists the C variants.
  Then its checks (`@check`), which `clock_costs.goose`'s comment
  describes.
  - `clock_costs-<board>-<build>-v1.log`: the probe's first version
    (`ec152d5`). Its check held `clock_gettime()` between the `micros()`
    read before it and the one after, which is right on the H7, where
    both read one clock. On the ESP32s the two start a constant apart, so
    there the check failed at every read (`bad_clock_gettime`).
  - `clock_costs-<board>-main.log`: its last version (`b134178`), on the
    ESP32s. The check takes how far apart the two clocks are at its start
    (`micros_ahead_us`) and holds them to it within 3 µs. The H7 didn't
    run this version: its ST-Link stopped answering after the runs above.
    The H7's `-v1` logs have every other line of it.
- `sync_stress.goose`, `qnode_stress.goose`, `spawn_costs.goose`,
  `pingpong_costs.goose`, `abort_records.goose`, `spawn_reclaim.goose`,
  `region_shrink.goose`: as in sections 2 to 6, on the H7.
- `conformance-h7-after.log`: `tests/conformance.py --target h7 --emulate`.

The benchmark suite's runs are in `bench/results/before/` (main) and
`bench/results/` (the change), named in section 7.
