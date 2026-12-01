# Spawning, 2026-11-30

The probes, stress programs and conformance runs behind
[Optimizations, section 4](../../../../docs/benchmarks/optimizations.md#4-spawning-a-workers-copy-of-the-globals).
Each log is one run, named `<program>-<board>-<build>.log`. The home
folder is shown as `~`.

| build | commit | built from |
|---|---|---|
| `main` | `7bd4af2` | worktrees `perf-before` (S3, WROOM) and `h7-before` (H7) |
| `main-probe1` | `7bd4af2`, with the probe's first version | the same |
| `main-marked` | `7bd4af2`, with the probe's first version and `experiment.patch` | worktrees `perf-qnodes` (S3, WROOM) and `h7-qnodes` (H7) |
| `v1` | `5e59547`, the change's first version | worktrees `perf-qnodes` (S3), `perf-qnode2` (WROOM) and `h7-qnodes` (H7) |
| `v2` | `0ab7aa1`, which leaves `calloc` alone where no PSRAM was found | the same |

The worktree paths all have the same length, which `abort_records`'
numbers depend on. The H7's conformance ran in Renode (`--emulate`), not
on the board. On the H7, `v1` and `v2` are the same code: the second
commit changes only the ESP32s' `mg_compat.c`. On the WROOM,
`spawn_costs` ran twice for `main` and for `v2`: `run1` while the change
was being made, and `run2` with the stress programs, after the suite.

The `wrover` logs are the WROVER-E's, run after the change was merged,
with the WROOM's image (`--target esp32`): `main` from worktree
`perf-before` and `v2` from `perf-qnode2`. In them the board's MAC
address, from the upload's output, is shown as `xx:xx:xx:xx:xx:xx`.

The programs are in `tests/stress/`:

- `spawn_costs.goose` and `spawn_costs.h` (new): a spawn and wait for an
  empty worker, 200 times after 5 warm-ups, twice (`@spawn first` and
  `@spawn again`), with the suite's globals (36,864 bytes). Then its parts
  timed alone (`@prof`, nanoseconds each): `calloc` and `free` of the
  globals' size, where `calloc` puts it and in internal RAM or PSRAM;
  `malloc` and `free`; `memset`; an empty pthread and an empty FreeRTOS
  task, each started and waited for. `@where` says where `calloc` puts a
  block: 1 internal RAM, 2 PSRAM. `@memset wrong_bytes` checks `memset` at
  every start offset 0 to 7 and length 0 to 200. The WROOM reports
  `failures 3`: it has no PSRAM, so the three PSRAM rows are refused and
  their times are of nothing.
  - The probe's first version (`main-probe1`, `main-marked`) is the same
    without the `memset` check, which was added with the H7's `memset`.
  - `main` ran the branch's copy of the probe, the same file as `v2`'s.
- `experiment.patch` stamps the time at 13 points of a spawn in the
  generated runtime (`components/microgoose/goose_runtime.c`), for
  `spawn_costs` to print as `@mark` lines: the mean time from the start of
  `thread_spawn` to each point, in hundredths of a µs. The points are
  listed at the top of the patch. It's an experiment, not part of the
  change.
- `sync_stress.goose`, `qnode_stress.goose`: as in sections 2 and 3.
- `abort_records.goose`, `spawn_reclaim.goose`, `region_shrink.goose`: as
  in section 2.

The benchmark suite's runs are in `bench/results/before/` (main) and
`bench/results/` (`v2`), named in section 4.
