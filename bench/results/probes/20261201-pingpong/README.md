# The round trip through queues, 2026-12-01

The probes, experiments, stress programs and conformance runs behind
[Optimizations, section 5](../../../../docs/benchmarks/optimizations.md#5-queues-the-round-trip).
Each log is one run, named `<program>-<board>-<build>.log`, where
`esp32` is the WROOM-32 and `wrover` the WROVER-E. The home
folder is shown as `~`, and the boards' MAC addresses, from the upload's
output, as `xx:xx:xx:xx:xx:xx`.

| build | commit | built from |
|---|---|---|
| `main` | `bc2a340`: main (`5856189`) with the probe; for the stress programs and conformance, `5856189` | worktrees `perf-before` (S3, WROOM), `perf-wrover` (WROVER-E) and `h7-before` (H7) |
| `s1` to `s5` | each step: `2894a82`, `f7d2e90`, `33cffdf`, `4ff67e2`, `6cb895e` | worktrees `perf-qnodes` (S3), `perf-qnode2` (WROOM) and `h7-qnodes` (H7) |
| `s6` | `528e4b2`, the change | the same, and `perf-qnode2` for the WROVER-E |
| `s5-iram` | `s5` with `CONFIG_FREERTOS_IN_IRAM=y` | worktrees `perf-layout` (S3) and `perf-layou2` (WROOM) |
| `s5-counts` | `s5` with `experiment-counts.patch` | worktree `perf-layout` |
| `s5-gives` | `s5` with `experiment.patch`, less its `goose_delay` loop | the same |
| `s5-pause` | `s5` with `experiment.patch` | the same |
| `main-counts`, `s5-counts`, `s6-counts` | `5856189`, `6cb895e` and `6cb895e` with step 6's spin, each with `count3.py`'s counters | worktrees `perf-layou2`, `perf-layout` and `perf-spinlk` |
| `s6-counts-spin2000`, `-spin8000`, `-spin4000` | `s6-counts` with the spin at 2, 8 and 4 µs | worktree `perf-spinlk` |

The worktree paths all have the same length, which `abort_records`'
numbers depend on. The H7's conformance ran in Renode (`--emulate`), not
on the board. On the H7, steps 2 to 6 don't change the code: the suite's
image built from `s5` has the same `.text` as one built from `s6`, byte
for byte, and the H7's stress programs ran on `s5`.

Logs of two earlier versions of the probe, which weren't committed, are
left out, as is one H7 run of the probe with its tasks at the wrong
priority.

The programs and experiments:

- `tests/stress/pingpong_costs.goose` and `pingpong_costs.h` (new): the
  suite's `pingpong`, 1,000 round trips after 20 warm-ups, twice
  (`round 0`, `round 1`), in nanoseconds:
  - `@rt goose_bench`: the suite's own loop, timed with `micros()`.
  - `@rt goose`: the same, timed with the cycle counter, with `qput` and
    the wait for the Pong apart (`@part`).
  - `@rt goose_cores`: the same, with a worker that counts the round
    trips it ran on each core (`@core`).
  - `@rt c`: the round trip in C through FreeRTOS queues (`mode 0`), task
    notifications (1), a mailbox under mg_sync's mutex and condition
    variable (2), binary semaphores (3) and a notification's value (4),
    with the task unpinned (`where 0`), on main's core (1) or on the other
    (2).
  - `@piece`: the pieces on one thread, 2,000 times each.
- `experiment-counts.patch`: counters in mg_sync for the probe to print
  as `@dbg` lines: locks that found the mutex held (`lock_slow`), and of
  those the ones that slept, condition waits, the wakes' gives, a
  waiter that saw its wake before it slept (`woken_before_take`), and the
  cycles spent waiting.
- `experiment.patch`: the gives and the waits timed on each core, in
  cycles (`@dbg`, at 240 MHz), and a loop, `goose_delay`, that spins
  for 0 to 12 µs before each `qput`, outside the timed span (`mode` is
  the pause in ns).
- `count3.py`: adds counters to mg_sync for `threads_costs.goose` and
  `threads_costs.h`. Each `@dbg` line counts, for a whole section: locks that found the mutex held
  (`lock_slow`), those that slept (`lock_sleeps`), condition waits,
  gives, gives for a mutex, spins for the critical section, and the
  cycles asleep and sleeps.
- `threads_costs.goose`: the suite's `queue_2000` (15 runs after 5
  warm-ups, `@q` min, mean and max in µs) and `spawn_wait` (50, in µs),
  three rounds.
- `setpad.py`: puts N bytes of `nop`s after `sleep_on`, in its section,
  for the H7's placement runs. Those runs are in `bench/results/dev/`,
  named `-main-padN` and `-after-padN`.
- `setpad_esp.py`: the same for the ESP32s, with zero bytes, which never
  run. The S3's runs of the suite's thread benchmarks
  (`--only threads`) with it are in `bench/results/dev/`, named
  `-main-threads-padN` and `-threads-padN`.
- `faults_costs.goose` and `faults_costs.h`: the suite's
  `fault_contained` and `spawn_wait`, and a contained empty worker, 50
  each after 5 warm-ups, three rounds, each spawn and wait timed apart
  with the cycle counter on main (`@f`, in ns), and mg_sync's counters
  when the build has `count3.py`'s (`@dbg`; zeros otherwise). Run on the
  S3 on main, each step, main again, the counter builds, and main and
  `s6` with 8 to 128 bytes after `sleep_on` (`-padN`, `setpad_esp.py`).
- `globals_where.py`: an experiment on the S3's `spawn_wait`. It records,
  for each worker, internal RAM free before its globals were allocated
  and where they went (`i` internal, `p` PSRAM), and prints the record
  when the program exits (`@mgg` lines). Its runs of the suite are in
  `bench/results/dev/`, named `-main-globals-where`,
  `-step5-globals-where` and `-globals-where`, each with the patch it
  made (`experiment.patch`).
- `queue_costs.goose` (section 2's probe) on the H7: `queue_costs-h7-*`.
- `spawn_costs.goose` (section 4's probe): on the S3 with the counter
  builds, and with the stress programs.
- `sync_stress.goose`, `qnode_stress.goose`, `abort_records.goose`,
  `spawn_reclaim.goose`, `region_shrink.goose`: as in sections 2 to 4.

The benchmark suite's runs are in `bench/results/before/` (main),
`bench/results/` (`s6`) and `bench/results/dev/`, named in section 5.
