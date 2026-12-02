# Raw data for Optimizations, section 9: the WROOM's memory rules

Every log behind
[section 9](../../../../docs/benchmarks/optimizations.md#9-the-wrooms-memory-rules),
taken on 2026-12-02. In each log the home folder is shown as `~` and MAC
addresses are masked. The suite's own runs are run folders under
`bench/results/`, `bench/results/before/` and `bench/results/dev/`; the
`suite-*.log` files here are what `bench/run.py` printed while making them.

## Builds

A log's name ends with the build it ran:

| in the name | commit | what it is |
|---|---|---|
| `main` | `1a8cf86` | main as the branch found it (section 8 merged with main) |
| `ce78e82` | `ce78e82` | step 1: a worker's copy of the globals holds only the part it uses |
| `784b4f1`, `cd6dafa` | the same code | step 2: `--worker-reserve` |
| `f1fc54f` | `f1fc54f` | step 3: without PSRAM or WiFi, a data stack leaves 8 KB |
| `c704e27` | `c704e27` | step 4: a spawn's native stack waits for finished workers. The change's code |

`-worker-reserve-4k` (or `-1k` on the H7) means the program was built with
that option. `-first` marks an earlier run of the same program on the same
build. Boards: `s3` (ESP32-S3, COM5), `esp32` (WROOM-32, COM3), `h7`
(STM32H743, ST-Link, or `h7-renode` in the emulator).

## The memory probe

- `memprobe.py` applies the probe to the ESP32 port: it fills each data
  stack with a pattern when it is reserved, finds how far it was written
  when it is released or the program ends, and records each reservation,
  release, refusal and copy of the globals with the heap's free bytes and
  largest block. `experiment-main.patch`, `experiment-f1fc54f.patch` and
  `experiment-c704e27.patch` are the port's diff with it applied. It is an
  experiment, never part of the port.
- `suite-probe-<board>-<build>.log`: the suite's program, once, with the
  probe. Lines starting `#mem` are its report: totals, each live stack,
  then the first 60 and the last 100 events (`M` a data stack reserved,
  `U` released with the bytes written and the thread's native stack left,
  `G` a copy of the globals, `W` a wait for finished workers, `R` a
  refusal).

## The new tests

- `worker_globals-*`: `tests/stress/worker_globals.goose`. `v1` took the
  heap's baseline before its first round, so it reports a loss on main
  too. `v2` takes it after, and the logs without a version are the test as
  committed, which allows for the runtime's pools.
- `wg_trend.goose` and `wg_trend-esp32-f1fc54f.log`: that test over 1,000
  rounds, printing the free heap as the rounds double.
- `low_heap-*`: `tests/stress/low_heap.goose`. `v1` is before it took its
  workers again 20 times. `low_heap-esp32-f1fc54f-new-rounds*.log` are the
  final test on the build before step 4, where it ends with `cannot create
  thread` when built with `--worker-reserve 4K`.
- `heap_needs-*`: `tests/stress/heap_needs.goose`.
- `gl_none.goose`, `gl_none_write.goose`, `gl_none.h` and their logs: a
  read and a write at the address a worker without globals is given.
- `own_globals-every-program.txt`: what `own_globals` decides for each
  worker entry of every Goose program in the repo and of Goose's samples
  (`corpus.py` prints it).

## The stress programs

`sync_stress`, `qnode_stress`, `spawn_costs`, `pingpong_costs`,
`abort_records`, `spawn_reclaim`, `region_shrink`, `clock_costs` and
`delay_early`, on `main`, at `f1fc54f` and at `c704e27`, on the S3 and the
WROOM. On the H7: all nine on `main`; `sync_stress`, `qnode_stress` and
`spawn_costs` at `f1fc54f`; and the other seven at `cd73810`, the branch's
head once main was merged in, where the H7's code is `f1fc54f`'s.

`spawn_costs-esp32-ab-*.log` are the WROOM's A/B of that probe: each
step's commit built again, `f1fc54f` with step 3's file put back
(`without-floor`), and `f1fc54f` with 12 and with 40 nops added to
`mmap()` by `pad_mmap.py`. Each log starts with the diff it was built
with.

## The H7

The H7's ST-Link stopped answering during the last round of board runs.
`spawn_costs-h7-f1fc54f-st-link-down.log` is the first run it failed
(`unable to connect to the target`), and
`conformance-h7-f1fc54f-st-link-down.log` shows it gone (`VID:PID
0000:0000`). After that the H7 ran in Renode, at `f1fc54f`:
`conformance-h7-renode-f1fc54f.log` (22 of 22), `spawn_reclaim`,
`region_shrink`, and `abort_records` as far as its first timed wait.
`worker_globals-h7-renode-*.log` show that test stopping at its first
`delay_ms`: Renode has no cycle counter, which the port's clock reads.

Once the ST-Link was replugged, `chainH2.sh` ran the rest on the board at
`cd73810`, with 20 s after each flash: the `*-h7-cd73810*.log` files, the
write at the address a worker without globals is given
(`gl_none_write-h7-cd73810.log`), and the conformance samples one at a
time (`conformance-h7-cd73810.log`: 22 of 22, the 22 result lines first,
then each sample's whole log).

## Conformance

`conformance-s3-c704e27.log` (24 of 24), `conformance-esp32-c704e27.log`
(21 of 21), `conformance-h7-cd73810.log` (22 of 22),
`conformance-s3-f1fc54f.log` (24 of 24) and the H7's in Renode above.

## Scripts

`chainA.sh`, `chainC.sh`, `chainH.sh`, `chainS.sh`, `chainF.sh`,
`chainB.sh`, `chainW.sh`, `chainE.sh`, `chainG.sh`, `chainZ.sh` and
`chainH2.sh` are the runs in the order they were made, each with a comment
on what it does.
`chainF.sh`'s first try failed at the link on every `main` build: `main`'s
build tool kept a generated runtime that the later commit had patched.
Those logs aren't kept, and the script says what was done about it.
`wroom_table.py` makes the section's WROOM table from run folders.
