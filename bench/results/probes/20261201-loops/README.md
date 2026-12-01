# Indexed loops, 2026-12-01

The probes, stress programs and conformance runs behind
[Optimizations, section 6](../../../../docs/benchmarks/optimizations.md#6-indexed-loops-matmul_f32-and-heapsort).
Each log is one run, named `<program>-<board>-<build>.log`, where
`esp32` is the WROOM-32. The home folder is shown as `~`, and the boards'
MAC addresses, from the upload's output, as `xx:xx:xx:xx:xx:xx`.

| build | commit | built from |
|---|---|---|
| `main` | `8386400` | worktree `loops-main` |
| `after` | `4043dff`, the change with the probe's first version; for `loops_costs`, `d681ac0`, with its last | worktree `loops-work` |

The two worktree paths have the same length, which `abort_records`'
numbers depend on. Both builds of `loops_costs` were built from
`loops-work`'s `tests/stress`: each with its own worktree's MicroGoose.
The H7's conformance ran in Renode (`--emulate`), not on the board. The
WROVER-E was off the USB after its suite runs, so its stress programs
and conformance weren't run.

The programs and scripts:

- `tests/stress/loops_costs.goose` and `loops_costs.h` (new): the
  suite's `heapsort` and `matmul_f32`, copied from `bench.goose` as they
  are (`goose`), and C versions that start from `bench.c`'s code and add
  one of Goose's ingredients at a time. `loops_costs.h`'s comment lists
  them. Each runs 15 times after 2 warm-ups, in three rounds (`round 0`
  to `round 2`); each `@p` line gives the fastest, the median and the
  slowest run in µs, and the result, which is the same in every line of a
  benchmark.
  - `loops_costs-<board>-<build>.log`: the probe's last version
    (`d681ac0`).
  - `loops_costs-<board>-<build>-v2.log`: its first committed version
    (`4043dff`). Its `c_i64` used C's signed `int64_t` arithmetic, where
    Goose's wraps, and its `c_i64_ovf_b8` and `c_i64_ovf` copied the
    overflow checks Goose emits only in debug builds (`GS_DEBUG 1`); the
    suite's are release builds, which have none. Its other variants are
    the same as the last version's.
- `build_elfs.py`: builds the suite's Goose image for each board as
  `bench/run.py` does, without flashing, and keeps the ELF and the
  generated C. Main's and the change's images were built with it from
  one worktree (`loops-elfs`, a path of the same length).
- `symdiff.py`: the functions whose size or address differs between two
  of those images.
- `codecmp.py`: the instructions `objdump -l` gives a range of `app.c`'s
  lines in two images, with addresses taken out, and whether they're the
  same. The change adds one line at the top of `app.c`, so the second
  image's lines are shifted back by one.
- `sync_stress.goose`, `qnode_stress.goose`, `spawn_costs.goose`,
  `pingpong_costs.goose`, `abort_records.goose`, `spawn_reclaim.goose`,
  `region_shrink.goose`: as in sections 2 to 5.
- `conformance-<board>-after.log`: `tests/conformance.py`.

The benchmark suite's runs are in `bench/results/before/` (main),
`bench/results/` (the change) and `bench/results/dev/` (the WROVER-E),
named in section 6.
