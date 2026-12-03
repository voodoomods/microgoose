# The H7's clock in Renode, 2026-12-03

What was run for the change that lets `delay_ms()` and timed waits return
when STM32H743 firmware runs in Renode, and what it does to the board.
The home folder is shown as `~` in every log.

| build | commit | built from |
|---|---|---|
| `base` | `fb193c4`, the branch's base (PR #63) | worktree `clock-rbase` |
| `first` | `014dea3`, the first version: a flag set at start-up | worktree `clock-renod` |
| the change | `974b1e7`, no flag: the tick checks the counter | worktree `clock-renod` |

The pull request has the change as one commit on main, after PR #63
merged; its `ports/` are `974b1e7`'s byte for byte, and main changed no
firmware after `fb193c4`. The two worktree paths have the same length. Renode was the
`docker.io/antmicro/renode:latest` image (1.16.1), run with Podman through
`bench/results/correctness/20261130T194559Z-h7-goose-0b52e83-event-wait-checks/renode_podman.py`
(`MG_RENODE` pointed at a `.bat` that runs it); Renode for Windows is
blocked by this PC's application control. CI runs Renode 1.17.1.

## In Renode

- **The starter program** (`microgoose new hello`, then `run
  hello/main.goose --target h7 --emulate --seconds 60`).
  `hello-renode-base.log`: `tick 0 at 1 ms`, then nothing for the 60
  seconds. `hello-renode.log`, the change: five ticks, at 1, 501, 1001,
  1501 and 2001 ms, and `program exited with code 0`.
- **`waits.goose`** (kept here), `waits-renode.log`: `micros()` reads 1000
  and then 4000 around a `delay_ms(3)`, each of three `delay_ms(1)` takes
  1000 µs, and `event_wait(200)` with nothing to wait for gives −1 after
  200 ms. The clock steps 1 ms at a time there.
- **`tests/stress/sync_stress.goose`**, `sync_stress-renode.log`: `@pass`.
  Its 60 timed waits on a condition variable end, none early, and so do
  its timed queue waits. On 2026-11-30 it stopped at those waits.
- **Conformance** (`tests/conformance.py --target h7 --emulate`),
  `conformance-renode.log`: 22 of 22 pass; `02_memory`, `21_raytrace` and
  `22_image_filters` are skipped on the H7, as before.

## On the board

- **Conformance** (`tests/conformance.py --target h7 NAME`, one sample a
  run, 20 s apart), `conformance-board.log`: 22 of 22 pass. After
  `16_records` the ST-Link dropped off USB, and `17_calc` and `18_json`
  stopped at OpenOCD's `open failed` before anything was flashed. Once it
  was back, the nine samples left ran and passed; the log keeps both
  parts. The first version passed 22 of 22 in one go
  (`conformance-board-first.log`).
- **The starter program**, `hello-board.log`: five ticks, at 0, 500, 1000,
  1500 and 2000 ms.
- **`tests/stress/clock_costs.goose`**: `@pass` on all three builds. Its
  `delay_ms(50)` takes 50,000 µs by `micros()`, and no read of the clock
  goes back across two wraps of the cycle counter. Cycles for 1,000 reads,
  the fastest and the median of 15, in each of its three rounds:

    | 1,000 reads | base | first | the change |
    |---|---|---|---|
    | `goose` (`micros()` from Goose), fastest | 49,746 | 49,870 | 49,746 |
    | `goose`, median | 49,746 | 49,885 | 49,746 |
    | `c_mg_micros`, fastest and median | 50,796 | 50,923 | 50,796 |
    | `c_clock_gettime`, fastest | 71,437 to 71,442 | 71,651 | 71,437 to 71,442 |
    | `c_clock_gettime`, median | 71,453 to 71,454 | 71,659 to 71,660 | 71,453 to 71,454 |

    The slowest 1,000 reads of each 15, the ones a tick lands in, took
    49,942 to 49,970 cycles on the base and 49,948 to 49,998 with the
    change (`goose`): the tick now does two loads and a compare more.

- **Why the first version cost 0.25% a read.** It kept a one-byte flag,
  set at start-up when the counter didn't count. The linker put that byte
  before the clock's state, `s_t`, which moved from `0x2400bad8` to
  `0x2400badc`. The code that reads the clock was the same bytes at the
  same addresses. The change keeps no flag and adds no data: every symbol
  in RAM is where the base has it.

## The benchmark suite

`python bench/run.py --target h7 --impl goose --boots 5 --dir dev --label
...`, runs in `bench/results/dev/`. Medians in µs, and means where the
median hides a difference. `latest` is the newest H7 run before this
work, `bench/results/20261202T144845Z-h7-goose-f1fc54f`: the same port
code as the base, built from another folder.

| benchmark | latest | base | the change | first |
|---|---|---|---|---|
| run | `…144845Z…f1fc54f` | `…002303Z…-base`, `…004440Z…-base-again` | `…005626Z…974b1e7-renode-clock` | `…002407Z…014dea3-renode-clock`, `…004338Z…-again` |
| `clock_1000` | 124 (mean 124.40) | 125 (124.60) | 124 (124.47) | 125 (124.93) |
| `crc32` | 1,682 | 1,682 | 1,681 | 1,681 |
| `heapsort` | 1,774 | 1,774 | 1,774 | 1,774 |
| `mandel_f64` | 7,251 | 7,250 | 7,251 | 7,251 |
| `mandel_f32` | 3,394 | 3,394 | 3,394 | 3,394 |
| `matmul_f32` | 614 | 614 | 614 | 614 |
| `queue_2000` | 4,277 | 4,208 | 4,175 | 4,315 |
| `pingpong` | 8 (8.11) | 8 (8.12) | 8 (8.24) | 8 (8.07) |
| `spawn_wait` | 65 (65.58) | 66 (65.70) | 65 (65.40) | 66 (65.88) |
| `scale_1w` | 26,552 | 26,552 | 26,552 | 26,553 |
| `scale_2w` | 26,629 | 26,630, 26,629 | 26,629 | 26,630 |
| `scale_4w` | 26,767 | 26,765, 26,766 | 26,766 | 26,766 |
| `scale_main` | 26,479 | 26,479 | 26,479 | 26,479 |
| `timer_idle_gap` | 1,000 | 1,000 | 1,000 | 1,000 |
| `timer_idle_wake` | 1 (0.60) | 0 (0.40, 0.46) | 1 (0.77) | 0 (0.45, 0.41) |
| `timer_busy_gap` | 1,000 | 1,000 | 1,000 | 1,000 |
| `timer_busy_wake` | 4 (4.20) | 4 (4.41, 4.40) | 4 (4.44) | 5 (4.64, 4.51) |
| `fault_contained` | 87 (87.48) | 87 (87.49, 87.68) | 87 (86.92) | 87, 86 (87.03, 87.10) |

The change against the base, the two built the same day from paths of the
same length:

- **Slower:** `pingpong`'s mean, 8.12 to 8.24 µs (1.5%); its median is 8
  in both. `timer_idle_wake`, whose samples are all 0 or 1 µs: 77% of them
  are 1 against 40% and 46%, so its median goes from 0 to 1. The runs of
  unchanged port code have 40% to 80% (the padded ones below).
  `timer_busy_wake`'s mean, 4.41 to 4.44 µs. `scale_main`'s mean, by
  0.5 µs in 26,479.
- **Faster:** `clock_1000`, 125 to 124 µs (mean 124.60 to 124.47).
  `queue_2000`, 4,208 to 4,175 µs (0.8%), and its slowest run 4,501 to
  4,351. `spawn_wait`, 66 to 65 µs. `fault_contained`'s mean, 87.5 to
  86.9 µs. `crc32`, by 1 µs.
- **The same:** both timers' gaps are 1,000 µs in all 5,000 samples of
  each, and the other benchmarks' medians are within 1 µs.

Each boot of a run gives the same median for `queue_2000`, and the two
runs of the base, and of the first version, gave the same numbers: what
moves it is the build, not the run.

**`queue_2000` follows where the code is, not what the tick does.** The
first version took 4,315 µs against the base's 4,208. Two builds of the
base's code, padded with `nop`s to the addresses the first version gave
every symbol (`padding.patch` in each run's folder), took 4,280 µs
(`…002729Z…-base-padded`) and, with four of those `nop`s run by each
tick, 4,368 µs (`…002852Z…-base-padded-4nops`). `latest`, the base's code
built from another folder, took 4,277. So this benchmark moves by a few
percent with placement alone, as
[Optimizations](../../../../docs/benchmarks/optimizations.md) found
before, and the change's 4,175 is one more placement, not a gain.

**What moved in the image.** `cmpfn.py` compares functions in two builds
of `bench/goose/bench.goose`; `compare.txt` is the base against the
change. `SysTick_Handler` grew from 96 to 164 bytes. `now_us`,
`clock_gettime` and `ev_push`, which read the clock, are the same bytes at
the same addresses. The port's code after `SysTick_Handler` is 68 bytes
further on, and `mg_sync.c`, FreeRTOS, the HAL and the C library 64. No
symbol in RAM moved.
