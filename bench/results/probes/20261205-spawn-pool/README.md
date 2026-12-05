# Raw data for Optimizations, section 15: spawning, a parked thread

Every log and run behind
[section 15](../../../../docs/benchmarks/optimizations.md#15-spawning-a-parked-thread),
taken on 2026-12-05 on the ESP32-S3 (COM5), the WROOM-32 (COM3, `esp32`
in names) and the WROVER-E (COM8, `wrover` in names: the WROOM's image on
a classic ESP32 with 8 MB of PSRAM). The S3 and the WROOM ran one at a
time, the other held in its ROM bootloader, since their GPIO4 pins are
connected on this bench. The WROVER-E, whose pins aren't wired to
theirs, ran while they did. In each log the home folder is shown as `~` and
MAC addresses are masked.

## Builds

Every build is `e38087e` (main on 2026-12-05) or that revision with the
change applied before it was committed. The change's runs list its files
as dirty in their `env.json`. main was built in a worktree of its own,
`.claude/worktrees/idle-main`, and the change in `spawn-new`, or for the
WROVER-E in `pool-wrov`, with the change's files copied from `spawn-new`
while that one ran QEMU: three paths of one length.

| name | what it is |
|---|---|
| `main` | `e38087e` as it is |
| `pool`, `full-after` | the change's first build, where a finished worker's thread parked on every ESP32, the WROOM included |
| `final`, `full-final` | the change: it parks only on a board with PSRAM. On the S3 its code differs from `pool` only by that check |
| `c-threads` | the suite's C, the `threads` group alone (`--only threads`) |
| `c-parked` | C with a parked task: `bench/c/bench.c` patched by `c_parked.py`, the `threads` group alone |
| `wrover-main`, `wrover-final` | main and the change on the WROVER-E |

## Files

- `c_parked.py`: run from a worktree's root, it patches
  `bench/c/bench.c` so that a joined task waits for the next spawn, two at
  most. `git checkout -- bench/c/bench.c` takes it out.
- `runs/`: `bench/run.py` run folders, 5 boots each. The whole suite
  (`full-after`, `full-final`, `wrover-main`, `wrover-final`), or the
  `threads` group (`c-threads`, `c-parked`). Made with

      python bench/run.py --target s3 --impl goose --boots 5 --dir probes/20261205-spawn-pool/runs --label full-final

  and `MG_PORT` set to the board's port. main's whole-suite runs on the S3
  and the WROOM, the section's "before", are in `bench/results/before/`
  (label `main`).
- `<program>-<board>-<build>.log`: `tests/stress/<program>.goose`, made
  with `microgoose run <program>.goose --target <board> --seconds 240`
  from `tests/stress/` (`--include <program>.h` where there is one,
  `--include qnode_stress.h` for `qnode_flow`, `--stack-report` for
  `stack_use`).
    - `spawn_costs`: a spawn and wait, 200 times after 5, and its parts.
      With the change it also prints how many workers ran on a parked
      thread (`@pool`).
    - `spawn_reclaim`: how far the free heap falls under its start while
      a loop spawns and waits.
    - `abort_records`, `contained_aborts`, `worker_globals`,
      `region_shrink`, `stack_use`, `qnode_flow`, `event_prio`, and on the
      WROOM `heap_needs` and `low_heap`. On the WROVER-E, main ran
      `spawn_costs`, `spawn_reclaim`, `abort_records`, `heap_needs` and
      `worker_globals`, and the change those and the others but
      `low_heap`, which is for a board without PSRAM.
    - `region_shrink` ends with "cannot create thread" on the ESP32s, as
      its header says, in every build.
    - The WROOM's `pool` logs are the memory it ran out of with threads
      parked there: `low_heap` was refused a data stack. Its `full-after`
      run is the suite with them: boots 4 and 5 stopped at `scale_4w`.
- `conformance-<board>-qemu-final.log`: `tests/conformance.py --emulate
  --target <board> --seconds 300` in QEMU (through Podman on this PC),
  with the change.
