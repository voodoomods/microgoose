# Optimizations

This page covers each change to MicroGoose's performance since
[`perf-baseline`](methodology.md#the-phases). The changes go one subsystem
at a time, in the order the baseline's
[findings](findings.md#what-the-baseline-points-to-largest-gap-first)
ranked the gaps. Each section gives:

- the cause and the change;
- the full suite before and after, on the boards the change touches;
- everything else that moved, regressions included;
- the checks that were run.

"Before" is main just before the change, measured again on the same board,
because main can change between the baseline and a change. Those runs are
in `bench/results/before/`. [Results](results.md) shows the latest runs
beside the baseline's.

## 1. The H7's FPU

**Cause.** The H7 port was built for software floating point, which is
PlatformIO's default for the board. The C reference built for the FPU
(`c-fpu`) ran floating-point work 8.6 to 14 times faster than the same C
without it.

**Change.**
- **Build:** the H7 port is built for the double-precision FPU
  (`-mfpu=fpv5-d16 -mfloat-abi=hard`) and links the hard-float newlib and
  libm.
- **FreeRTOS:** the H7 now uses FreeRTOS's ARM_CM4F port. At a task switch
  it saves the task's FPU registers, if the task has used them.
- **`setjmp` and `longjmp`:** the port has its own pair. The toolchain's
  newlib (GCC 7.2.1) has two problems for hard float:
  - its `setjmp` saves r4–r11, sp and lr, but not the FPU's d8–d15, and
    hard-float code keeps values in those across calls;
  - its `jmp_buf` has no room for them.

  An abort in a contained worker returns through this pair.
- **Fault report:** a fault while lazily stacking a task's FPU registers
  into a stack guard now counts as a native stack overflow, as the other
  stacking faults do.

**Before and after.** H7, 5 boots each. Before is
[20261130T041848Z-h7-goose-892b62a-main](https://github.com/voodoomods/microgoose/tree/main/bench/results/before/20261130T041848Z-h7-goose-892b62a-main)
at `892b62a`. After is
[20261130T041715Z-h7-goose-caf99aa](https://github.com/voodoomods/microgoose/tree/main/bench/results/20261130T041715Z-h7-goose-caf99aa).

| H7, medians | before (µs) | after (µs) | after ÷ before | after ÷ `c-fpu` |
|---|---|---|---|---|
| `clock_1000` | 751 | 751 | 1.000 | 3.07 |
| `crc32` | 1,723 | 1,723 | 1.000 | 0.71 |
| `heapsort` | 1,776 | 1,799 | 1.013 | 2.18 |
| `mandel_f64` | 75,453 | 7,259 | 0.096 | 1.04 |
| `mandel_f32` | 53,072 | 3,391 | 0.064 | 0.92 |
| `matmul_f32` | 5,724 | 970 | 0.169 | 1.60 |
| `queue_2000` | 9,743 | 9,814 | 1.007 | 5.33 |
| `pingpong` | 17 | 16 | 0.941 | 2.00 |
| `spawn_wait` | 456 | 323 | 0.708 | 3.44 |
| `scale_main` | 279,898 | 26,479 | 0.095 | 1.04 |
| `scale_1w` | 280,251 | 26,813 | 0.096 | 1.05 |
| `scale_2w` | 280,822 | 27,150 | 0.097 | 1.05 |
| `scale_4w` | 281,764 | 27,808 | 0.099 | 1.07 |
| `timer_idle_gap` | 1,000 | 1,000 | 1.000 | 1.00 |
| `timer_idle_wake` | 1 | 1 | 1.000 | 0.50 |
| `timer_busy_gap` | 1,000 | 1,000 | 1.000 | 1.00 |
| `timer_busy_wake` | 4 | 4 | 1.000 | 0.01 |
| `fault_contained` | 479 | 346 | 0.722 | — |

**Floating point.** Floating-point work runs 5.9 to 15.6 times faster.
Mandelbrot in `f64` is 1.04 times `c-fpu`, and in `f32` it is 0.92 times
`c-fpu`, so it's faster than C.

**`spawn_wait` and `fault_contained`: 133 µs faster, by accident.** Both
spawn a worker and wait for it. Neither runs any floating point. Main
before the change took as long as the baseline (456 and 479 µs). What
was measured:

- **The code is the same.** Every function on the spawn path has the same
  size in both builds: the C library's `memset`, `memcpy` and allocator,
  FreeRTOS's task creation, and the port's `pthread_create` and worker
  start. The one exception is the context switch.
- **Its place in memory isn't.** newlib-nano's `memset` is a loop that
  writes one byte at a time. In the old build it starts 4 bytes past an
  8-byte boundary, so its 32-bit store instruction straddles one. In the
  new build it starts on a boundary.
- **That placement alone costs a third.** The same loop, copied in
  assembly to both placements and timed with the cycle counter over
  16 KB, took 2.0 cycles a byte on the boundary and 3.0 cycles a byte off
  it, in 6 of 6 runs.
- **A spawn uses `memset` a lot.** One spawn and wait writes 33,100 bytes
  with it (counted by wrapping it at link time), including the 16 KB
  FreeRTOS fills each new task's stack with. At one cycle a byte that is
  about 83 µs of the 133. The rest isn't explained.

So this gain comes from where the linker placed `memset`, not from the
FPU, and another change in layout could take it away. It also points at
the spawning work (item 3): every spawn fills 33 KB one byte at a time.

**Other movements**, all smaller than 2%:
- **`heapsort`: 1.3% slower** in every boot (1,776 against 1,799 µs). It
  runs no floating point. Code placement, which moved `crc32` by 12%
  between two C builds of the baseline, would explain it. That's a
  hypothesis.
- **`timer_idle_wake`'s mean: 0.80 to 0.95 µs.** The median stayed at
  1 µs. 0.15 µs is about 60 cycles. That fits the FPU registers now being
  saved when switching to a task that has used them, as the program's
  task has. Also a hypothesis.
- **`queue_2000`: 0.7% slower; `pingpong`'s mean 1.3% faster.**

**Checks.**
- **Results:** every benchmark's result matches C's, in all 5 boots.
- **Conformance:** `tests/conformance.py --target h7` passes 22 of 22, as
  before.
- **Stress programs:** `abort_records`, `spawn_reclaim` and
  `region_shrink` give the same results as before. `abort_records`'s
  memory costs match to the byte (8,536 and 8,152).
- **FPU registers** (`tests/stress/fpu_registers.goose`, new):
  - **The new pair:** it keeps all of d8–d15. Built with newlib's pair
    instead, the same check reports all eight changed.
  - **Task switches:** two tasks computing a Mandelbrot set in `f64`,
    switched at every 1 ms tick, both get the result one task gets alone,
    in 10 of 10 rounds.
  - **Aborts:** after each of 50 contained aborts in a worker computing in
    floats, the next worker's result is right.
  - **Without the fix:** with newlib's pair, the contained aborts still
    came out right. No frame above the runtime's `setjmp` keeps a float
    in d8–d15 today, so nothing that runs now depended on the new pair.
- **Overflows:** both are still reported as such:
  - a data stack overflow (`examples/overflow.goose`);
  - a native call stack overflow, from a recursion with a float in every
    frame.
- **Size:** the image went from 60,372 to 56,588 bytes of flash, because
  the software floating-point routines are gone. The routines that
  convert 64-bit integers to and from `f64` stay, since the FPU has no
  instruction for that; C links the same ones.

**What it leaves.**
- **`matmul_f32`** is now 1.60 times `c-fpu`. Software floating point had
  hidden that: the baseline had it at 1.07 times `c`. The ESP32s run it at
  3.0 and 3.5 times C. The baseline's findings put that, as a hypothesis,
  down to bounds checks and `i64` indexes (item 5).
- **Stale H7 builds.** The H7 build doesn't rebuild when a header given
  with `-include` changes (`mg_prefix.h` or `mg_baremetal.h`), because
  PlatformIO's dependency scanner doesn't see those headers. This change
  alters the compiler flags, which rebuilds everything, so it isn't
  affected. It is a separate defect.

## 2. Queues: the runtime's locks

**Cause.** A message through a queue allocates a node and copies the
value into it, takes the queue's mutex and gives it back twice, signals
its condition variable once, and frees the node. The new
`tests/stress/queue_costs.goose` times each of those on main, in two
rounds of 2,000. The ranges below cover both rounds, in nanoseconds:

| main | S3 | WROOM | H7 |
|---|---|---|---|
| a mutex taken and given back | 4,401–4,410 | 5,412–5,438 | 867–871 |
| a signal with nobody waiting | 5,954–5,970 | 7,208–7,228 | 133–145 |
| `malloc` and `free`, 32 bytes | 5,230–6,200 | 8,771–9,948 | 989–1,046 |
| `qput`, on one thread | 16,009–16,016 | 19,735–19,754 | 2,530–2,686 |
| `qget`, on one thread | 7,705–7,706 | 9,441–9,459 | 2,088–2,120 |
| a message from a worker to main | 22,372–22,448 | 45,153–45,402 | 4,714–4,725 |

- **The ESP32s.** The runtime used ESP-IDF's pthreads. A pthread mutex
  there is a FreeRTOS mutex. A signal takes a lock of its own, even when
  nobody waits. Two mutex round trips and a signal add up to 14.8 µs of a
  message on the S3, and 18.1 µs on the WROOM.
- **The H7.** The port made a FreeRTOS mutex for each pthread mutex.
  Taking one and giving it back went through FreeRTOS's semaphore
  calls. Its condition variables were already a list of waiting tasks
  under a critical section, so a signal with nobody waiting was cheap.
  Two mutex round trips and a signal add up to 1.9 µs of a message.

**Change.** `components/microgoose/mg_sync.c` implements the runtime's
mutexes and condition variables on FreeRTOS, for all three boards:

- **Mutexes.** A mutex is its pthread word: free, held, or held with a
  task that may be waiting. Taking a free one, and giving back one that no
  task waits for, are one compare-and-swap each.
- **Signals.** A condition variable's word counts the tasks waiting on
  it, so a signal with nobody waiting is one load.
- **Waiting.** A task that has to wait joins one list, kept under a
  critical section, and sleeps on its task notification until a wake
  takes it off the list.
- **Timed waits** take their deadline on `CLOCK_MONOTONIC`, the clock the
  runtime gives them, and never end before it.
- **No priority inheritance.** Every Goose task runs at one priority.

On the ESP32s, `core.py` makes the runtime include `mg_sync.h`, which
renames the runtime's pthread calls. The rest of ESP-IDF keeps its own
pthreads. On the H7, the pthread names are aliases of these functions,
in place of the port's.

The same probe on the branch. On the ESP32s, mg_sync's functions are
timed beside ESP-IDF's, which take as long as they did on main. On
the H7, the pthread names are mg_sync's functions, so both time the
same code, and the ranges cover both:

| branch | S3 | WROOM | H7 |
|---|---|---|---|
| a mutex taken and given back | 382–392 | 453–469 | 181–183 |
| a signal with nobody waiting | 90–92 | 109–116 | 45–54 |
| `qput`, on one thread | 6,105–6,109 | 7,688–7,689 | 1,289–1,367 |
| `qget`, on one thread | 3,538–3,539 | 4,290–4,301 | 830–870 |
| a message from a worker to main | 4,257–4,272 | 12,664–13,018 | 2,066–2,072 |

**Before and after.** 5 boots each, built from git worktrees with paths
of the same length (see the checks).

- **S3.** Before:
  [20261130T064459Z-s3-goose-40e2958-main](https://github.com/voodoomods/microgoose/tree/main/bench/results/before/20261130T064459Z-s3-goose-40e2958-main)
  at `40e2958`. After:
  [20261130T070403Z-s3-goose-b25e5ac](https://github.com/voodoomods/microgoose/tree/main/bench/results/20261130T070403Z-s3-goose-b25e5ac).
- **WROOM.** Before:
  [20261130T065811Z-esp32-goose-40e2958-main](https://github.com/voodoomods/microgoose/tree/main/bench/results/before/20261130T065811Z-esp32-goose-40e2958-main).
  After:
  [20261130T070055Z-esp32-goose-b25e5ac](https://github.com/voodoomods/microgoose/tree/main/bench/results/20261130T070055Z-esp32-goose-b25e5ac).
  As in every WROOM run, each boot stops at `scale_2w`, for lack of
  memory (findings item 3).
- **H7.** Before:
  [20261130T134345Z-h7-goose-52b6bb6-main](https://github.com/voodoomods/microgoose/tree/main/bench/results/before/20261130T134345Z-h7-goose-52b6bb6-main)
  at `52b6bb6`: main with the realloc fix (findings item 5), which this
  change is built on. After:
  [20261130T134428Z-h7-goose-b25e5ac](https://github.com/voodoomods/microgoose/tree/main/bench/results/20261130T134428Z-h7-goose-b25e5ac).
- **`b25e5ac`**, where every board's "after" was built, holds the same
  code as this change's commit, `35b265e`. The two differ only in
  results and docs.

| S3, medians | before (µs) | after (µs) | after ÷ before | after ÷ `c` |
|---|---|---|---|---|
| `clock_1000` | 855 | 855 | 1.000 | 1.00 |
| `crc32` | 3,567 | 3,567 | 1.000 | 0.90 |
| `heapsort` | 4,815 | 4,815 | 1.000 | 1.99 |
| `mandel_f64` | 166,166 | 166,166 | 1.000 | 1.00 |
| `mandel_f32` | 7,451 | 7,451 | 1.000 | 1.03 |
| `matmul_f32` | 3,874 | 3,874 | 1.000 | 3.00 |
| `queue_2000` | 44,954 | 8,417 | 0.187 | 2.44 |
| `pingpong` | 71 | 38 | 0.535 | 2.53 |
| `spawn_wait` | 1,476 | 1,422 | 0.963 | 17.56 |
| `scale_1w` | 629,107 | 628,982 | 1.000 | 1.03 |
| `scale_2w` | 326,990 | 326,876 | 1.000 | 1.04 |
| `scale_4w` | 330,718 | 330,695 | 1.000 | 1.05 |
| `scale_main` | 631,151 | 631,150 | 1.000 | 1.03 |
| `timer_idle_gap` | 1,000 | 1,000 | 1.000 | 1.00 |
| `timer_idle_wake` | 13 | 13 | 1.000 | 1.62 |
| `timer_busy_gap` | 1,000 | 1,000 | 1.000 | 1.00 |
| `timer_busy_wake` | 1,180 | 536 | 0.454 | 0.39 |
| `fault_contained` | 1,635 | 1,594.5 | 0.975 | — |

| WROOM, medians | before (µs) | after (µs) | after ÷ before | after ÷ `c` |
|---|---|---|---|---|
| `clock_1000` | 584 | 584 | 1.000 | 1.00 |
| `crc32` | 3,702 | 3,702 | 1.000 | 0.89 |
| `heapsort` | 5,614 | 5,614 | 1.000 | 1.96 |
| `mandel_f64` | 171,323 | 171,323 | 1.000 | 1.00 |
| `mandel_f32` | 8,432 | 8,432 | 1.000 | 1.08 |
| `matmul_f32` | 4,976 | 4,976 | 1.000 | 3.47 |
| `queue_2000` | 85,535 | 25,730 | 0.301 | 5.44 |
| `pingpong` | 96 | 52 | 0.542 | 2.48 |
| `spawn_wait` | 334 | 262 | 0.784 | 2.67 |
| `scale_1w` | 653,213 | 653,107 | 1.000 | 1.04 |

| H7, medians | before (µs) | after (µs) | after ÷ before | after ÷ `c-fpu` |
|---|---|---|---|---|
| `clock_1000` | 751 | 751 | 1.000 | 3.07 |
| `crc32` | 1,723 | 1,723 | 1.000 | 0.71 |
| `heapsort` | 1,799 | 1,799 | 1.000 | 2.18 |
| `mandel_f64` | 7,259 | 7,258 | 1.000 | 1.04 |
| `mandel_f32` | 3,391 | 3,391 | 1.000 | 0.92 |
| `matmul_f32` | 970 | 969 | 0.999 | 1.60 |
| `queue_2000` | 9,804 | 4,369 | 0.446 | 2.37 |
| `pingpong` | 16 | 11 | 0.688 | 1.38 |
| `spawn_wait` | 323 | 454 | 1.406 | 4.83 |
| `scale_1w` | 26,813 | 26,941 | 1.005 | 1.05 |
| `scale_2w` | 27,149 | 27,406 | 1.009 | 1.06 |
| `scale_4w` | 27,806 | 28,320 | 1.018 | 1.09 |
| `scale_main` | 26,479 | 26,478 | 1.000 | 1.04 |
| `timer_idle_gap` | 1,000 | 1,000 | 1.000 | 1.00 |
| `timer_idle_wake` | 1 | 1 | 1.000 | 0.50 |
| `timer_busy_gap` | 1,000 | 1,000 | 1.000 | 1.00 |
| `timer_busy_wake` | 4 | 4 | 1.000 | 0.01 |
| `fault_contained` | 347 | 477 | 1.375 | — |

**Against the other implementations.** Medians in µs. Goose is after this
change; the others are their latest runs, in [Results](results.md):

| | Goose | C | Rust | TinyGo | MicroPython |
|---|---|---|---|---|---|
| S3 `queue_2000` | 8,417 | 3,456 | 1,963 | 4,909 | 275,329 |
| S3 `pingpong` | 38 | 15 | 6 | 10 | 1,029 |
| WROOM `queue_2000` | 25,730 | 4,726 | 2,297 | 8,378 | 905,506 |
| WROOM `pingpong` | 52 | 21 | 7 | 17 | 2,526 |
| H7 `queue_2000` | 4,369 | 1,841 | 556 | 1,372 | 99,881 |
| H7 `pingpong` | 11 | 8 | 2 | 3 | 659 |

H7's C is `c-fpu`.

**`spawn_wait` and `fault_contained` on the H7: 40% slower, from where
`memset` landed.** `spawn_wait` went from 323 to 454 µs, and
`fault_contained` from 347 to 477, in every boot. Section 1 found the cause
of the opposite move. newlib-nano's `memset` writes a byte at a time, at
2.0 cycles a byte when it starts on an 8-byte boundary and 3.0 when it
starts 4 bytes past one. A spawn and wait writes 33,100 bytes with it. On
main, `memset` starts on a boundary (`0x08009ca0`). With this change it
starts 4 bytes past one (`0x08009ccc`).

- **The test.** The port was given its own `memset`: the same seven
  instructions as newlib-nano's, in assembly. It was built once on a
  boundary and once 4 bytes past one, with nothing else changed. Each run
  keeps its patch as `experiment.patch`. Both images match the hashes in
  their runs' `env.json`, with `memset` at `0x08005d80` and `0x08005d84`:
  [on a boundary](https://github.com/voodoomods/microgoose/tree/main/bench/results/dev/20261130T135159Z-h7-goose-b25e5ac-memset-at-0)
  and [4 bytes past](https://github.com/voodoomods/microgoose/tree/main/bench/results/dev/20261130T135242Z-h7-goose-b25e5ac-memset-at-4),
  5 boots each:

  | H7, medians (µs) | main | this change | `memset` on a boundary | 4 bytes past |
  |---|---|---|---|---|
  | `spawn_wait` | 323 | 454 | 319 | 455 |
  | `fault_contained` | 347 | 477 | 342 | 477 |
  | `scale_1w` | 26,813 | 26,941 | 26,806 | 26,942 |
  | `scale_2w` | 27,149 | 27,406 | 27,135 | 27,408 |
  | `scale_4w` | 27,806 | 28,320 | 27,777 | 28,325 |

- **So the locks didn't slow spawning.** With `memset` on a boundary,
  `spawn_wait` and `fault_contained` take 4 and 5 µs less than on main.
- **The `scale` runs too.** `scale_1w`, `scale_2w` and `scale_4w` start
  1, 2 and 4 workers. With this change they lost 128, 257 and 514 µs:
  about 130 µs a worker, as `spawn_wait` did. With `memset` on a boundary
  they're within 0.1% of main.
- **Not fixed here.** This change leaves `memset` where the linker puts
  it, and any change can move it again, as section 1 and this one show.
  A `memset` that doesn't depend on where it lands is a change of its own
  (see "What it leaves").

**Other movements.**
- **Spawning got faster on the ESP32s.** `spawn_wait` went from 1,476 to
  1,422 µs on the S3, and from 334 to 262 µs on the WROOM.
  `fault_contained` went from 1,635 to 1,594.5 µs on the S3. All three
  moved in every boot. Spawning takes the runtime's thread mutex, and
  `thread_wait` waits on its condition variable, so the cheaper locks
  would explain it. That's a hypothesis: nothing timed those parts alone.
- **`timer_busy_wake` on the S3: no change.** In the full suite its median
  went from 1,180 to 536 µs. But its boot medians after the change spread
  from 200 to 854 µs, and at `perf-baseline` it was 147. Run alone
  (`--only timers`, two runs of 5 boots for each build, in
  `bench/results/dev/`), it was 1,053 µs before in both runs, and 1,072.5
  and 1,073 after. Every one of those runs spread from about 550 to
  1,550 µs. So the suite's number depends on what ran before it, and
  alone the branch wakes 20 µs (1.9%) later. Why isn't measured.
- **Free heap at the start** went up by 1,640 bytes on the S3 and 1,700
  on the WROOM. ESP-IDF's pthreads allocate memory for a mutex or a
  condition variable on its first use, and mg_sync allocates none. That
  would account for it, but the bytes weren't counted.
- **Size:** the S3's image went from 251,968 to 251,904 bytes, and its
  static RAM from 59,792 to 59,824. The WROOM's went from 232,224 to
  232,256 bytes, and 57,220 to 57,228. ESP-IDF's pthreads are still
  linked: workers are still started with `pthread_create`.
- **Free heap on the H7.** At the start it went down by 68 bytes
  (362,856 against 362,924) in every boot. Why isn't measured. From
  `pingpong` on it was 532 bytes higher than main's, then 632 from
  `scale_1w` and 820 from `timer_busy`. Main's port made a FreeRTOS
  mutex on a pthread mutex's first use, and a list on a condition
  variable's, and mg_sync makes neither. That would account for the
  rise, but the bytes weren't counted.
- **A finished worker held after `queue_2000` on the H7, in 5 of 5
  boots** (main: 4 of 5), about 16.5 KB. It's the race in findings
  item 2: `thread_wait` can wake before the worker it waits for has
  marked itself done, and then that worker is freed at the next spawn.
- **`timer_busy_wake` on the H7: 11 wakes a tick late.** The median
  stayed at 4 µs, and the mean went from 4.0 to 6.6 µs: in one boot of
  five, 11 of the 1,000 wakes came 997 to 999 µs late. None came late in
  the 10 boots of the `memset` test, which have the same locks. None
  came late in the 41 boots of H7 runs before this change either. A
  hypothesis, from reading the port: `event_wait` checks for an event,
  then registers to be woken by the next one. An event that comes in
  between wakes nobody, so the wait sleeps until the next 1 ms tick.
  That would be a defect in the port's `event_wait`, apart from the
  locks. It isn't confirmed here. It was afterwards, with a second
  cause, and fixed in the port:
  [findings, item 8](findings.md#correctness-issues-found-while-measuring).
- **Size on the H7:** the image went from 56,612 to 56,660 bytes of
  flash, and static RAM from 53,580 to 53,588.

**Checks.**
- **Results:** every benchmark's result matches C's, in every boot on
  every board.
- **Conformance:** `tests/conformance.py` passes 24 of 24 on the S3, 21 of
  21 on the WROOM, and 22 of 22 on the H7.
- **Locks under load** (`tests/stress/sync_stress.goose`, new):

  | | S3 | WROOM | H7 |
  |---|---|---|---|
  | mutex: 5 tasks, 100,000 increments, count exact | yes | yes | yes |
  | unlocks that woke a waiter | 33,364 | 21,082 | 12,285 |
  | 2 tasks taking turns, 4,000 turns, woken out of turn | 0 | 0 | 0 |
  | 3 tasks taking turns, 6,000 turns, woken out of turn | 81 | 93 | 3,150 |
  | 60 timed waits: early / latest past deadline (µs) | 0 / 1,000 | 0 / 998 | 0 / 1,002 |
  | queues: 9,000 messages, 3 producers, 3 consumers, sum and order | right | right | right |
  | `qget<T>(1000)`, message after 20 ms: came after (µs) | 20,007 | 19,767 | 20,039 |
  | `qget<T>(15)`, nothing sent: timed out after (µs) | 15,460 | 15,741 | 15,566 |

  With 3 tasks, a broadcast wakes all of them and only one has its turn,
  so out-of-turn wakes are expected there. With 2, a signal wakes the one
  whose turn it is. The 15 ms timeout ends on the 1 ms tick after its
  deadline is reached, and `micros()` started up to a tick before it.

  On the H7, the same program was built for main, with the port's own
  functions in place of mg_sync's (findings item 7 has the runs). It
  fails there: 51 of the 60 timed waits end early, by up to 0.9 ms. Its
  3 tasks woke out of turn 13 to 17 times in three runs, against 3,150
  with this change. A hypothesis, from reading both: mg_sync wakes the
  task that has waited longest first, and main's port woke the newest
  first. On one core the woken tasks then run in that order. A task
  that wakes out of turn and waits again goes behind the task whose
  turn comes next, so the same order can come back at every turn. With
  main's order it goes in front, and the next turn ends the pattern.
  What that costs a program isn't measured.
- **Stress programs**, against main built from a path of the same length.
  `abort_records` keeps each abort's message, which ends with the source
  file's absolute path, so its numbers change with the path's length.
  - `region_shrink` ends as on main on both ESP32s.
  - **WROOM `abort_records`:** the 50 unwaited aborts keep 25,856 bytes
    (main 25,852), and the 50 plain waits 26,240 (main 26,228). After
    4,000 to 16,000 spawns, one abort costs 32 bytes less than on main,
    in each of the four rounds.
  - **S3 `abort_records`:** the unwaited aborts keep 42,344 and 42,348
    bytes in two runs, against 42,356 in both of main's. The other
    numbers move in steps of 16,492 bytes, one finished worker's memory,
    by whether ESP-IDF's idle task has freed that worker when the heap is
    measured. Main gave the same numbers in both its runs. The branch
    gave different ones in each, for example 49,476 and −16,492 bytes for
    the 200 waited aborts, against main's −16,492.
  - **`spawn_reclaim`:** the lowest free heap, in steps of the same
    16.5 KB, was 82,772 bytes below the start for main on the S3 (twice),
    and 82,564 and 99,056 for the branch. On the WROOM it was 66,280 for
    main and 33,088 for the branch. These are finished workers ESP-IDF
    hadn't freed yet (findings item 3).
  - **H7:** `abort_records` and `region_shrink` give main's results, to
    the byte. `spawn_reclaim` spawns and waits for 1,000 workers. Its
    lowest free heap was 120 bytes below the start for main, in three
    runs, and 16,716 bytes below for the branch, in three runs. With the
    branch, from the 131st or 202nd spawn on, a finished worker was
    sometimes still held at the next spawn. That's the race in findings
    item 2, which the branch apparently hits more often. The next spawn
    frees it, so they don't pile up: each run ended 24 bytes below the
    start.
- **Timed waits after the wall clock is set**
  (`tests/stress/wall_clock.goose`, new): see below.

**A correctness fix that came with it: timed waits after the wall clock
is set (ESP32s).** `ntp_sync` sets the wall clock. After that, a timed
queue wait (`qget<T>(ms)`) on main can't receive anything.
- **Cause.** The runtime gives a timed wait a deadline on the monotonic
  clock, which counts from boot. ESP-IDF's `pthread_cond_timedwait`
  compares it with the wall clock instead, by which it has long passed,
  so it returns at once without letting go of the queue's mutex. The
  runtime checks the deadline on its own clock, finds time left, and
  waits again. So it spins, holding the mutex, until its deadline, and
  no message can arrive.
- **Test.** `wall_clock.goose` runs two waits before and after setting
  the wall clock: a worker sends a message after 20 ms while main waits
  up to 500 ms for it, then main waits 50 ms for a message nobody sends.
  After the set, on main, the message didn't arrive during the wait on
  either ESP32: the wait ran its full 500 ms, and the message was found
  afterwards. On the branch it arrived after 20.1 ms on the S3 and 19.5 ms
  on the WROOM, and the 50 ms waits took 50.5 and 50.7 ms. Before the
  set, both builds were right. The H7 has no wall clock to set, and
  the test passes there with this change.
- mg_sync's timed waits use the monotonic clock, so the same change fixes
  it. The findings list it as item 6.

**And one on the H7: timed waits that ended early.** Main's port counted
a timed wait's 1 ms ticks from when the wait started, so it could time
out up to a tick before its deadline. In `sync_stress`, built for main
with the port's functions, 51 of 60 timed waits did, by up to 0.9 ms.
The runtime's queue waits check the time again and wait on, so Goose's
`qget<T>(ms)` wasn't affected. C code that waits directly was. With
mg_sync none ended early. The findings list it as item 7.

**What it leaves.**
- **The allocator.** With the locks this cheap, a 32-byte `malloc` and
  `free` take 6 µs on the S3, 9 to 10 µs on the WROOM and 1.0 µs on
  the H7, against `qput`'s 6.1, 7.7 and 1.3 µs. Every message
  allocates a node, and `qget`'s caller frees it. That's the next
  change. Done: [section 3](#3-queues-the-message-nodes).
- **`memset` on the H7.** newlib-nano's writes a byte at a time, and
  where the linker puts it decides about 130 µs of every spawn: gained
  by accident in section 1, lost here. A `memset` that neither depends
  on its placement nor writes a byte at a time belongs to the spawning
  work (item 3 in the findings' list of gaps), measured as a change of its
  own.
- **The H7's `event_wait`** may wake a tick late, as in
  `timer_busy_wake` above. That's for the port, to confirm and fix
  apart from this change. Done:
  [findings, item 8](findings.md#correctness-issues-found-while-measuring).
- **A message on the WROOM** takes 12.7 to 13.0 µs from a worker to main,
  about as long as `qput` and `qget` on one thread together (12.0 µs). On
  the S3 it takes 4.3 µs, less than half of that. On both boards the probe
  reports the worker on core 0 and main on core 1, so their work could
  overlap. On the S3 it apparently does, and on the WROOM it apparently
  doesn't. Why isn't measured. With queue nodes from a cache it takes
  3.0 to 3.2 µs ([section 3](#3-queues-the-message-nodes)).

## 3. Queues: the message nodes

**Cause.** Each message through a queue is a node: `qput` mallocs it and
copies the value in, and `qget`'s caller copies the value out and frees it.
The new `tests/stress/alloc_costs.goose` times what a 32-byte `malloc` and
`free` are made of on main (`c11151a`). It runs four rounds of 2,000: two
alone, and two with a worker waiting, as a queue's producer would be. The
ranges below cover all four, in nanoseconds:

| main | S3 | WROOM | H7 |
|---|---|---|---|
| `malloc` and `free`, one at a time | 6,178–6,180 | 9,924–9,929 | 994–1,017 |
| one `malloc` of 500 in a row | 4,906–4,955 | 6,532–6,542 | 498–542 |
| then one `free` of 500 | 2,794–2,797 | 3,425–3,436 | 489–505 |
| `heap_caps_malloc` and `heap_caps_free`, internal RAM | 5,889–5,891 | 9,621–9,624 | — |
| `multi_heap_malloc` and `multi_heap_free`, on a heap of the probe's own | 2,887–2,917 | 3,515–3,570 | — |
| the allocator's lock, taken and given back | 761–763 | 923–925 | 425–451 |
| this core's interrupts masked and unmasked | 129–132 | 125–127 | 75 |
| a compare-and-swap that succeeds, and one back | 263–265 | 305–311 | 113 |

- **The ESP32s.** A small `malloc` goes to `heap_caps_malloc` for internal
  RAM. With `heap_caps_free` that takes 5.9 µs on the S3 and 9.6 on the
  WROOM. The same allocator (ESP-IDF's `multi_heap`) on a heap of the
  probe's own takes 2.9 and 3.5 µs. From ESP-IDF's source: `heap_caps_malloc`
  looks through the registered heaps for one with the memory asked for,
  and `heap_caps_free` looks for the heap that holds the block. That search
  would be the difference, but it wasn't timed alone. Each heap has a lock,
  which takes 0.76 µs to take and give back on the S3 and 0.92 on the WROOM.
- **The H7.** newlib-nano's `malloc` and `free` take 1.0 µs together. The
  port's lock around them suspends the scheduler and takes 0.43 to 0.45 µs
  of that.

**Change.** `components/microgoose/mg_qnode.c` keeps queue nodes in a
cache, on all three boards:

- **Size classes.** Nodes up to 128 bytes, header included, come from the
  cache, in one size class for each 16 bytes. `queue_2000`'s 16-byte
  message makes a 32-byte node. Larger nodes come from `malloc`.
- **Free.** A free pushes the node onto its class's shared list with one
  compare-and-swap, from any core.
- **Alloc.** An alloc takes a node from its own core's list, with that
  core's interrupts masked, so no other task runs there in between. When
  that list is empty, it takes the whole shared list with one
  compare-and-swap. Nothing ever takes a single node off the shared list.
  That rules out the ABA problem, where a lock-free list hands out a node
  that's in use.
- **Chunks.** When both lists are empty, the cache mallocs a 512-byte chunk
  and cuts it into nodes. It takes 8 chunks at most (4 KB) and keeps them
  until reset. Past that, nodes come from `malloc` as before. The 4 KB
  limit was chosen before the suite ran, and wasn't changed after. It is
  about 1.2% of the S3's free internal RAM at boot and 1.7% of the WROOM's
  (333,491 and 243,696 bytes, from `alloc_costs`).
- **Hooks.** `core.py` adds `#include "mg_qnode.h"` right after the queue
  declarations, in the runtime and in the generated program, in a board's
  build with threads. From there on in those files:
  - `free` is `mg_qnode_free`. It knows the cache's nodes by their address
    and passes anything else to the C library.
  - `qput`'s `malloc` is `mg_qnode_alloc`.
  - The build stops if the runtime's text isn't where `core.py` expects
    it.

On the branch, the same probe times the cache's own alloc and free of a
32-byte node, freed and taken back as a message's node is. That takes
672–698 ns on the S3, 862–892 on the WROOM and 311–312 on the H7: about
a ninth, an eleventh and a third of what `malloc` and `free` take on
main.

**The first version lost on the H7.** The suite with the first version
(`e74ea37`) took `queue_2000` from 8,417 to 4,731 µs on the S3 and from
25,734 to 5,725 on the WROOM. But on the H7 it went from 4,465 to 4,756 µs:
6.5% slower, in every boot.

- **Where its nodes came from.** The new `tests/stress/qnode_flow.goose`
  runs `queue_2000`'s pattern 17 times and counts where each run's nodes
  came from. On the H7, 1,320 to 1,645 of each run's 2,000 nodes came
  from `malloc` because the cache was full. With one core, more messages
  wait at once than the cache's 128 nodes of 32 bytes.
- **What a node from `malloc` cost.** It paid for the cache's work first.
  The alloc counted it with a compare-and-swap, and the free compared it
  with all 8 chunks.
- **`queue_costs`** keeps 2,000 messages waiting on one thread, so most of
  its nodes come from `malloc`. In ns:

  | H7 | main | first version | second version |
  |---|---|---|---|
  | `qput`, on one thread | 1,281–1,444 | 1,616–1,733 | 1,504–1,636 |
  | `qget`, on one thread | 838–839 | 997–1,058 | 839–842 |
  | a message from a worker to main | 2,027–2,062 | 2,251–2,449 | 2,095–2,177 |

- **The second version (`8fa701f`)** makes a node from `malloc` cost little
  more than `malloc`:
  - The alloc counts it under the mask it already holds, with no
    compare-and-swap.
  - The free first checks the one address range that holds every chunk,
    and a node outside it goes straight to the C library. The range's low
    end only goes down and its high end only up. A free that races with a
    new chunk can only see a range that's too wide, never one that misses
    its node's chunk.

  The second version is the one measured below. The first version's runs
  are in `bench/results/dev/`.

**Before and after.** 5 boots each, built from git worktrees with paths
of the same length.

- **S3.** Before:
  [20261130T204336Z-s3-goose-c11151a-main](https://github.com/voodoomods/microgoose/tree/main/bench/results/before/20261130T204336Z-s3-goose-c11151a-main).
  First version:
  [20261130T205204Z-s3-goose-e74ea37](https://github.com/voodoomods/microgoose/tree/main/bench/results/dev/20261130T205204Z-s3-goose-e74ea37).
  After:
  [20261130T215426Z-s3-goose-8fa701f](https://github.com/voodoomods/microgoose/tree/main/bench/results/20261130T215426Z-s3-goose-8fa701f).
- **WROOM.** Before:
  [20261130T205204Z-esp32-goose-c11151a-main](https://github.com/voodoomods/microgoose/tree/main/bench/results/before/20261130T205204Z-esp32-goose-c11151a-main).
  First version:
  [20261130T204336Z-esp32-goose-e74ea37](https://github.com/voodoomods/microgoose/tree/main/bench/results/dev/20261130T204336Z-esp32-goose-e74ea37).
  After:
  [20261130T215426Z-esp32-goose-8fa701f](https://github.com/voodoomods/microgoose/tree/main/bench/results/20261130T215426Z-esp32-goose-8fa701f).
  As in every WROOM run, each boot stops at `scale_2w` for lack of memory
  (findings item 3).
- **H7.** Before:
  [20261130T210926Z-h7-goose-c11151a-main](https://github.com/voodoomods/microgoose/tree/main/bench/results/before/20261130T210926Z-h7-goose-c11151a-main).
  First version:
  [20261130T211148Z-h7-goose-e74ea37](https://github.com/voodoomods/microgoose/tree/main/bench/results/dev/20261130T211148Z-h7-goose-e74ea37).
  After:
  [20261130T213202Z-h7-goose-8fa701f](https://github.com/voodoomods/microgoose/tree/main/bench/results/20261130T213202Z-h7-goose-8fa701f).
- **`8fa701f`**, where every board's "after" was built, holds this
  change's code. Later commits add only results and docs.

| S3, medians | before (µs) | first version (µs) | after (µs) | after ÷ before | after ÷ `c` |
|---|---|---|---|---|---|
| `clock_1000` | 855 | 855 | 855 | 1.000 | 1.00 |
| `crc32` | 3,567 | 3,567 | 3,567 | 1.000 | 0.90 |
| `heapsort` | 4,815 | 4,815 | 4,815 | 1.000 | 1.99 |
| `mandel_f64` | 166,166 | 166,166 | 166,166 | 1.000 | 1.00 |
| `mandel_f32` | 7,451 | 7,451 | 7,451 | 1.000 | 1.03 |
| `matmul_f32` | 3,874 | 3,874 | 3,874 | 1.000 | 3.00 |
| `queue_2000` | 8,417 | 4,731 | 4,238 | 0.504 | 1.23 |
| `pingpong` | 38 | 28 | 28 | 0.737 | 1.87 |
| `spawn_wait` | 1,422 | 1,449 | 1,430 | 1.006 | 17.65 |
| `scale_1w` | 628,983 | 629,031 | 628,998 | 1.000 | 1.03 |
| `scale_2w` | 326,876 | 326,937 | 326,923 | 1.000 | 1.04 |
| `scale_4w` | 330,617 | 330,648 | 330,664 | 1.000 | 1.05 |
| `scale_main` | 631,150 | 631,150 | 631,150 | 1.000 | 1.03 |
| `timer_idle_gap` | 1,000 | 1,000 | 1,000 | 1.000 | 1.00 |
| `timer_idle_wake` | 13 | 13 | 13 | 1.000 | 1.62 |
| `timer_busy_gap` | 1,000 | 1,000 | 1,000 | 1.000 | 1.00 |
| `timer_busy_wake` | 362 | 65 | 556 | 1.536 | 0.40 |
| `fault_contained` | 1,593 | 1,650 | 1,639.5 | 1.029 | — |

| WROOM, medians | before (µs) | first version (µs) | after (µs) | after ÷ before | after ÷ `c` |
|---|---|---|---|---|---|
| `clock_1000` | 584 | 584 | 584 | 1.000 | 1.00 |
| `crc32` | 3,702 | 3,702 | 3,702 | 1.000 | 0.89 |
| `heapsort` | 5,614 | 5,614 | 5,614 | 1.000 | 1.96 |
| `mandel_f64` | 171,323 | 171,323 | 171,323 | 1.000 | 1.00 |
| `mandel_f32` | 8,432 | 8,432 | 8,432 | 1.000 | 1.08 |
| `matmul_f32` | 4,976 | 4,976 | 4,976 | 1.000 | 3.47 |
| `queue_2000` | 25,734 | 5,725 | 5,721 | 0.222 | 1.21 |
| `pingpong` | 52 | 36 | 37 | 0.712 | 1.76 |
| `spawn_wait` | 262 | 284 | 275 | 1.050 | 2.81 |
| `scale_1w` | 653,076 | 653,133 | 653,112 | 1.000 | 1.04 |

| H7, medians | before (µs) | first version (µs) | after (µs) | after ÷ before | after ÷ `c-fpu` |
|---|---|---|---|---|---|
| `clock_1000` | 754 | 754 | 753 | 0.999 | 3.07 |
| `crc32` | 1,723 | 1,723 | 1,723 | 1.000 | 0.71 |
| `heapsort` | 1,799 | 1,802 | 1,802 | 1.002 | 2.18 |
| `mandel_f64` | 7,258 | 7,258 | 7,259 | 1.000 | 1.04 |
| `mandel_f32` | 3,391 | 3,391 | 3,391 | 1.000 | 0.92 |
| `matmul_f32` | 970 | 970 | 970 | 1.000 | 1.60 |
| `queue_2000` | 4,465 | 4,756 | 4,400 | 0.985 | 2.39 |
| `pingpong` | 11 | 9 | 9 | 0.818 | 1.12 |
| `spawn_wait` | 320 | 321 | 320 | 1.000 | 3.40 |
| `scale_1w` | 26,807 | 26,808 | 26,806 | 1.000 | 1.05 |
| `scale_2w` | 27,138 | 27,137 | 27,136 | 1.000 | 1.05 |
| `scale_4w` | 27,780 | 27,781 | 27,780 | 1.000 | 1.07 |
| `scale_main` | 26,479 | 26,479 | 26,479 | 1.000 | 1.04 |
| `timer_idle_gap` | 1,000 | 1,000 | 1,000 | 1.000 | 1.00 |
| `timer_idle_wake` | 1 | 1 | 1 | 1.000 | 0.50 |
| `timer_busy_gap` | 1,000 | 1,000 | 1,000 | 1.000 | 1.00 |
| `timer_busy_wake` | 5 | 5 | 4 | 0.800 | 0.01 |
| `fault_contained` | 341 | 345 | 344 | 1.009 | — |

**Against the other implementations.** Medians in µs. Goose is after this
change; the others are their latest runs, in [Results](results.md):

| | Goose | C | Rust | TinyGo | MicroPython |
|---|---|---|---|---|---|
| S3 `queue_2000` | 4,238 | 3,456 | 1,963 | 4,909 | 275,329 |
| S3 `pingpong` | 28 | 15 | 6 | 10 | 1,029 |
| WROOM `queue_2000` | 5,721 | 4,726 | 2,297 | 8,378 | 905,506 |
| WROOM `pingpong` | 37 | 21 | 7 | 17 | 2,526 |
| H7 `queue_2000` | 4,400 | 1,841 | 556 | 1,372 | 99,881 |
| H7 `pingpong` | 9 | 8 | 2 | 3 | 659 |

H7's C is `c-fpu`.

- **The ESP32s.** Goose's `queue_2000` is now 1.23 and 1.21 times C's, and
  less than TinyGo's. It's still 2.2 and 2.5 times Rust's. `pingpong` is
  1.87 and 1.76 times C's, and behind Rust's and TinyGo's.
- **The H7.** `queue_2000` is still 2.39 times C's, 3.2 times TinyGo's and
  7.9 times Rust's.

**Where `queue_2000`'s nodes come from.** `qnode_flow` runs
`queue_2000`'s pattern 17 times after boot, with nothing else before it.
The cache keeps its chunks from one run to the next.

| `qnode_flow`, after this change | S3 | WROOM | H7 |
|---|---|---|---|
| median of the 17 runs (µs) | 3,655 | 5,656 | 4,367 |
| runs with no node from `malloc` | 12 | 11 | 0 |
| their times (µs) | 3,261–4,433 | 4,736–7,344 | — |
| nodes from `malloc` in the other runs | 100–372 | 8–579 | 1,360–1,616 |
| their times (µs) | 4,715–6,461 | 4,021–9,776 | 4,242–4,710 |

- **S3.** The first 11 runs needed 5 chunks and took 3,261 to 3,889 µs.
  The 12th filled the cache, took 372 nodes from `malloc` and 6,461 µs.
  After that, runs took 0 to 202 nodes from `malloc`, in 4,433 to
  4,954 µs.
- **WROOM.** The first 11 runs needed 2 to 4 chunks and took 4,736 to
  7,344 µs. The 12th and 13th filled the cache, with 258 and 579 nodes
  from `malloc`, in 7,350 and 9,776 µs. The last four took 8 to 26 nodes
  from `malloc` and were the fastest of the 17, at 4,021 to 4,561 µs.
  Why isn't measured.
- **H7.** Every run filled the cache: 1,360 to 1,616 of its 2,000 nodes
  came from `malloc`. With one core, more messages wait at once than the
  cache holds.

**Other movements.**
- **Spawning on the ESP32s: slower in the suite, not alone.** In the suite,
  `spawn_wait` took 8 µs longer on the S3 and 13 µs on the WROOM, and the
  S3's `fault_contained` 46.5 µs longer, in every boot. Both come after
  `queue_2000` in the suite. So they were run again, 5 boots each, with
  nothing using a queue before them. For `spawn_wait`, the threads group
  ran with `spawn_wait` first. `fault_contained` ran alone
  (`--only faults`). The runs are in `bench/results/dev/`, each with its
  `experiment.patch`:

  | medians (µs) | main | this change |
  |---|---|---|
  | S3 `spawn_wait`, in the suite | 1,422 | 1,430 |
  | S3 `spawn_wait`, first ([main](https://github.com/voodoomods/microgoose/tree/main/bench/results/dev/20261130T224706Z-s3-goose-c11151a-spawn-first), [this change](https://github.com/voodoomods/microgoose/tree/main/bench/results/dev/20261130T224826Z-s3-goose-8fa701f-spawn-first)) | 1,426.5 | 1,425 |
  | S3 `fault_contained`, in the suite | 1,593 | 1,639.5 |
  | S3 `fault_contained`, alone ([main](https://github.com/voodoomods/microgoose/tree/main/bench/results/dev/20261130T224420Z-s3-goose-c11151a-faults-only), [this change](https://github.com/voodoomods/microgoose/tree/main/bench/results/dev/20261130T224543Z-s3-goose-8fa701f-faults-only)) | 1,590 | 1,598 |
  | WROOM `spawn_wait`, in the suite | 262 | 275 |
  | WROOM `spawn_wait`, first ([main](https://github.com/voodoomods/microgoose/tree/main/bench/results/dev/20261130T224543Z-esp32-goose-c11151a-spawn-first), [this change](https://github.com/voodoomods/microgoose/tree/main/bench/results/dev/20261130T224420Z-esp32-goose-8fa701f-spawn-first)) | 268 | 269 |

  - Run first, `spawn_wait` takes the same time with and without the
    cache, within 1.5 µs.
    Alone, `fault_contained` took 8 µs (0.5%) longer, in every boot. Why
    isn't measured.
  - So most of the suite's difference comes from running after
    `queue_2000`. A hypothesis: the chunks the cache keeps from then on
    change where a spawn's allocations land in the heap. That wasn't
    tested.
  - `queue_2000` moves with the order too. With `spawn_wait` first, it took
    4,443 µs on the S3 and 5,526 on the WROOM, against 4,238 and 5,721 in
    the suite. Main's took 8,449 and 25,599, against 8,417 and 25,734.
- **The H7's `heapsort` and `fault_contained`.** `heapsort` went from 1,799
  to 1,802 µs (0.2%), and `fault_contained` from 341 to 344 (0.9%), in
  every boot. Neither uses a queue. The cache's code moves what the
  linker places after it, which section 2 found can move timings, but
  that wasn't checked here.
- **A message from a worker to main** (`queue_costs`) takes 2.1 to 2.3 µs
  on the S3, against 4.2 on main, and 3.0 to 3.2 on the WROOM, against
  13.0. On the H7 it takes 2.1 to 2.2 µs, against 2.0 to 2.1.
- **Many messages waiting: slower.** `queue_costs` puts 2,000 messages on a
  queue before it takes any, on one thread. More messages wait than the
  cache holds, so most nodes come from `malloc`, after the cache's check.
  In ns:

  | `queue_costs` | main | this change |
  |---|---|---|
  | S3 `qput` | 6,105–6,109 | 6,381–6,556 |
  | S3 `qget` | 3,538–3,540 | 3,760–3,860 |
  | WROOM `qput` | 7,686–7,687 | 7,943–8,209 |
  | WROOM `qget` | 4,292–4,301 | 4,252–4,384 |
  | H7 `qput` | 1,281–1,444 | 1,504–1,636 |
  | H7 `qget` | 838–839 | 839–842 |

  That's 3 to 9% more on the ESP32s for `qput` and the S3's `qget`. A
  program that keeps more messages waiting than the cache holds pays it.
  How much of it is the cache's check isn't measured. On the H7, `malloc`
  itself is slower on the branch (see "What it leaves").
- **A worker held after `queue_2000` on the H7: in 0 of 5 boots** (main: 4
  of 5), about 16.5 KB. It's the race in findings item 2, which this
  change doesn't touch. Section 2's runs held one in 5 of 5 boots.
- **`timer_busy_wake` on the S3** went from 362 to 556 µs in the suite. Its
  boot medians spread from 200 to 536 µs on main, and from 36 to 802 after
  the change. Section 2 found that the suite's number depends on what ran
  before it.
- **Free heap.**
  - At the start, 192 bytes less on the S3, 208 on the WROOM and 92 on the
    H7.
  - After `queue_2000`, 4,320 bytes less than main on the S3, 4,336 on the
    WROOM and 4,248 on the H7 (against main's one boot that held no
    worker). Less what was missing at the start, that's 4,128, 4,128 and
    4,156 bytes: the cache's 8 chunks of 512 bytes, and the allocator's
    headers. In one WROOM boot the cache took 6 chunks, and 3,096 bytes.
  - The cache keeps them until reset.
- **Size.**
  - The S3's image went from 251,904 to 252,464 bytes, and its static RAM
    from 59,824 to 60,016.
  - The WROOM's went from 232,256 to 232,896 bytes, and 57,228 to 57,436.
  - The H7's went from 57,564 to 58,176 bytes, and 53,588 to 53,744.

**Checks.**
- **Results:** every benchmark's result matches C's, in every boot on
  every board.
- **Conformance:** `tests/conformance.py` passes 24 of 24 on the S3 and 21
  of 21 on the WROOM, on the boards, and 22 of 22 on the H7 in Renode
  (`--emulate`).
- **The cache under load** (`tests/stress/qnode_stress.goose`, new):

  | | S3 | WROOM | H7 |
  |---|---|---|---|
  | 24,000 messages with nodes of 32, 64, 128 and 136 bytes, 2 producers, a consumer for each size, queues of 32: count, sum and each producer's order | right | right | right |
  | main sends itself 1,000 messages before taking any, twice: nodes from `malloc` | 968, 968 | 978, 978 | 968, 968 |
  | 200 rounds of 10 blocks from `malloc`, `calloc` and `realloc`, 1 to 600 bytes, freed through the cache's `free`: bytes wrong | 0 | 0 | 0 |
  | nodes from the cache / from `malloc`, cache full / from `malloc`, larger than 128 bytes | 11,554 / 8,898 / 6,093 | 11,863 / 8,570 / 6,108 | 12,430 / 7,757 / 6,111 |
  | the whole heap's check (`heap_caps_check_integrity_all`) | passes | passes | — |

  The bursts' messages all came back intact and in order. The counts
  include the `qput`s that found their queue full, which free their node
  and try again: that's why more than 6,000 nodes came from `malloc` for
  being too large.
- **Locks under load** (`sync_stress`, from section 2) passes on all three
  boards.
- **Stress programs**, against main built from a path of the same length:
  - **`abort_records`:** its numbers differ from main's by steps of 16,492
    bytes (a finished worker not yet freed) and by 4 to 104 bytes.
    - On the WROOM, an abort after 4,000 to 16,000 spawns costs 28 to 32
      bytes more than on main, in each of the four rounds: about what it
      costs on the S3 and the H7.
    - The 50 unwaited aborts keep 8 more bytes on both ESP32s.
    - The 50 plain waits keep 68 more on the WROOM, 4 more on the H7 and
      8 fewer on the S3.
    - Why isn't measured.
  - **`spawn_reclaim`** ends within 4 bytes of where main does, on every
    board. Its lowest free heap moves in the same 16.5 KB steps on the
    ESP32s. On the H7 it was 16,716 bytes below the start, against
    main's 16,696.
  - **`region_shrink`** ends with the same error as main on every board.
    It sends a message before its first measure, and from there it has
    668 to 828 bytes less free than main. On the H7 it ends with 512 bytes
    more in use than main: one chunk. A hypothesis: the cache's first chunk
    is most of the difference. It wasn't counted byte by byte.
- **Unit tests** (`tests/test_fs.py`, `tests/test_fixes.py`) check the
  build's hooks: the include comes before every queue call in the runtime
  and the program, adding it twice changes nothing, and an unknown
  runtime stops the build.
- **Raw data.** Every probe, stress and conformance log behind this
  section is in
  [bench/results/probes/20261130-queue-nodes](https://github.com/voodoomods/microgoose/tree/main/bench/results/probes/20261130-queue-nodes).

**What it leaves.**
- **The H7's `queue_2000`** is still 2.39 times C's. Most of its nodes
  come from `malloc`, because one core lets more messages wait than the
  cache holds. A larger cap would help this benchmark, but the cap was set
  before the suite ran, and isn't tuned to it. Where the rest of the time
  goes isn't profiled.
- **Nodes on one core's list** can't be used by the other core. When the
  shared list is empty, a core grows the cache or falls back to `malloc`,
  even while the other core holds free nodes.
- **The chunks stay** until reset: up to 4 KB the rest of the program
  can't use after a burst has passed.
- **Many messages waiting** cost 3 to 9% more on the ESP32s, as above.
- **`malloc` on the H7 is slower on the branch.** `alloc_costs` times a
  `malloc` and `free` at 1,062 to 1,089 ns, against 994 to 1,017 on main,
  and one `malloc` of 500 in a row at 575 to 616 ns, against 498 to 542.
  Nothing in the cache runs in those. Why isn't measured.
- **Spawning after `queue_2000`** is slower on the ESP32s. Whether the
  chunks are why wasn't tested.
