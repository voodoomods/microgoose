# `delay_ms` on the ESP32s, before and after the fix

The runs behind
[correctness item 9](../../../../docs/benchmarks/findings.md#correctness-issues-found-while-measuring).
Each log is one run, named `<program>-<board>-<build>.log`, where `esp32`
is the WROOM-32. The home folder is shown as `~`, and the boards' MAC
addresses, from the upload's output, as `xx:xx:xx:xx:xx:xx`.

| build | the ESP32 port's `mg_delay_ms` |
|---|---|
| `before` | `ac24a29`'s: `vTaskDelay` for that many 1 ms ticks |
| `after` | `4ae2230`'s, the fix: the whole ticks blocked, the rest waited out on `micros()`'s clock |

Both builds are from one worktree, with the same probe (`166a6a2`); for
`before`, `mg_delay_ms` alone was put back as it was. The H7 has its own
`delay_ms`, which this change doesn't touch, and wasn't run: its ST-Link
wasn't answering.

## The probe

`tests/stress/delay_early.goose` and `delay_early.h` time `delay_ms(ms)`
calls with `micros()`, 5,700 a run:

- `spread`: before each call the probe spins for 0 to 999 µs, a different
  length each time, so the calls start at every point in the 1 ms tick.
- `loop`: the calls come one after another, as in a program's loop.
- `worker`: as `spread`, from a worker thread.

`early` is the calls that took less than `ms` × 1,000 µs. `not idle` is
the time per call that a core had something to run during the wait,
beyond what it has during a plain `vTaskDelay`, from the cycles each
core's idle task ran. The probe checks that measure in each run against
a wait it makes itself, 300 µs spun and then 3 ms blocked: it read 312
and 313 µs on the S3 and 316 and 319 on the WROOM.

## Before

| ms, mode | calls | S3: early | shortest µs | longest µs | not idle µs | WROOM: early | shortest µs | longest µs | not idle µs |
|---|---|---|---|---|---|---|---|---|---|
| 1, spread | 1,000 | 500 | 9 | 1,504 | 12 | 212 | 12 | 1,786 | 12 |
| 1, loop | 1,000 | 1,000 | 719 | 998 | 8 | 999 | 999 | 1,664 | 12 |
| 2, spread | 1,000 | 495 | 1,505 | 2,504 | 12 | 213 | 1,787 | 2,787 | 12 |
| 2, loop | 1,000 | 1,000 | 1,845 | 1,998 | 8 | 1,000 | 1,863 | 1,999 | 12 |
| 10, spread | 300 | 148 | 9,516 | 10,489 | 12 | 60 | 9,813 | 10,786 | 12 |
| 10, loop | 300 | 300 | 9,836 | 9,998 | 8 | 300 | 9,866 | 9,999 | 12 |
| 50, spread | 100 | 55 | 49,516 | 50,482 | 6 | 23 | 49,812 | 50,778 | 9 |
| 50, loop | 100 | 100 | 49,855 | 49,998 | 4 | 100 | 49,865 | 49,999 | 7 |
| 10, worker | 100 | 98 | 9,036 | 10,001 | | 98 | 9,035 | 10,000 | |
| all | 5,700 | 3,696 | | | | 3,005 | | | |

## After

| ms, mode | calls | S3: early | shortest µs | longest µs | not idle µs | WROOM: early | shortest µs | longest µs | not idle µs |
|---|---|---|---|---|---|---|---|---|---|
| 1, spread | 1,000 | 0 | 1,001 | 1,507 | 109 | 0 | 1,000 | 1,788 | 30 |
| 1, loop | 1,000 | 0 | 1,001 | 1,506 | 271 | 0 | 1,000 | 1,789 | 142 |
| 2, spread | 1,000 | 0 | 2,001 | 2,507 | 107 | 0 | 2,000 | 2,788 | 27 |
| 2, loop | 1,000 | 0 | 2,001 | 2,506 | 258 | 0 | 2,000 | 2,788 | 119 |
| 10, spread | 300 | 0 | 10,001 | 10,504 | 113 | 0 | 10,000 | 10,787 | 27 |
| 10, loop | 300 | 0 | 10,001 | 10,506 | 264 | 0 | 10,000 | 10,788 | 112 |
| 50, spread | 100 | 0 | 50,001 | 50,483 | 125 | 0 | 50,000 | 50,779 | 25 |
| 50, loop | 100 | 0 | 50,001 | 50,003 | 321 | 0 | 50,000 | 50,788 | 120 |
| 10, worker | 100 | 0 | 10,001 | 10,005 | | 0 | 10,000 | 10,002 | |
| all | 5,700 | 0 | | | | 0 | | | |

What the numbers show:

- **No call is early now**, on either board, from the main thread or a
  worker.
- **The longest waits are where they were.** The fix only adds to a wait
  that would have been short. On the main thread a wait could already
  run up to 0.51 ms over on the S3 and 0.79 ms on the WROOM, before and
  after; the worker's ran no more than 5 µs over. The cause of the
  main thread's wasn't looked into.
- **What it costs.** The end of a wait that `vTaskDelay` would have cut
  short is spun, so that core isn't idle for it: 25 to 125 µs a call
  with the calls spread over the tick, and 112 to 321 µs with the calls
  back to back, whatever the wait's length, against 4 to 12 µs before.
  In a loop of `delay_ms(1)` that is 27% of the wait on the S3 and 14% on
  the WROOM; in a loop of `delay_ms(50)`, 0.6% and 0.2%. The rest of the
  wait is blocked, as before.

## Other runs on the fix

- `clock_costs-<board>-after.log`: `tests/stress/clock_costs.goose`, the
  probe that first showed the fault. Its `delay_ms(50)` took 50,005 µs
  on the S3 and 50,169 on the WROOM, and it passes on both.
- `conformance-<board>-after.log`: `tests/conformance.py --target s3` and
  `--target esp32`. On the S3 all 24 samples that run there pass, and
  `02_memory` is skipped. On the WROOM all 21 pass, and `02_memory`,
  `21_raytrace`, `22_image_filters` and `25_serialize` are skipped: they
  need more RAM than the board has.
- The unit tests (`tests/test_fixes.py`, `test_fs.py`, `test_headers.py`,
  `test_bench.py`): 44 passed, 1 skipped.
