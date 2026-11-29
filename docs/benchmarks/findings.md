# Benchmark findings: the baseline

This page covers MicroGoose at [`perf-baseline`](methodology.md#the-phases)
against native C. Both run on the same three boards, with the same clocks,
RTOS settings, priorities and stack sizes. Each number comes from the runs
in [Results](results.md): 5 boots per run, every sample pooled, at
revision `d9d2275`. That revision is `perf-baseline` plus the benchmark
code, with no runtime changes. The ratios below are Goose's median divided
by C's, so 2.0 means Goose took twice as long.

Each finding says what was measured. Where it offers a reason, it's marked
as a hypothesis: the profiling phase will test it, and nothing has been
optimized yet.

## Where Goose matches C

| | S3 | WROOM | H7 |
|---|---|---|---|
| `mandel_f64` | 1.00 | 1.00 | 1.01 |
| `mandel_f32` | 1.03 | 1.08 | 1.04 |
| `scale_main` (Mandelbrot at 64 × 48, 256 iterations) | 1.03 | — | 1.00 |
| `clock_1000` | 1.00 | 1.00 | 2.90 (see below) |
| `timer_idle_gap`, `timer_busy_gap`: 1 ms ticks, timestamps 1000 µs apart (p99) | equal | equal | equal |

Floating-point loops with few array accesses compile to code as fast as
C's. The program's own tasks don't hold the timers up, idle or busy, in
either language.

## Where Goose is ahead

- **Timer wake-up while a worker computes.** A worker spins at the same
  priority as the program, and a 1 ms timer ticks. This is the time from
  the tick to the program having it:

  | | Goose median (p99) | C median (p99) |
  |---|---|---|
  | WROOM | 17 µs (17) | 1,357 µs (1,856) |
  | H7 | 4 µs (4) | 663 µs (965) |
  | S3 | 147 µs (1,554) | 1,386 µs (1,884) |

  The H7 port waits for an interrupt one priority up, so the interrupt
  switches to the waiting task at once (PR #30). The C reference waits on a
  FreeRTOS queue at the worker's priority, so it gets the core only when
  the time slice ends.

  The C medians stay nearly constant within a boot but differ between
  boots: on the H7 they range from 115 to 965 µs. That fits the phase
  between the timer and the 1 ms tick, which is fixed for a boot
  (hypothesis).

  On the S3, Goose's per-boot medians spread from 14 to 1,058 µs, so its
  result there depends on where the scheduler puts the worker. That is not
  established yet. A C programmer would raise the waiting task's priority,
  and the C reference deliberately doesn't, to keep the priorities equal.
  So this measures MicroGoose's default against C's default, not against
  tuned C.
- **`crc32`.** 0.90 on the S3, 0.89 on the WROOM and 0.79 on the H7: Goose
  was faster in every run. Code placement alone moves this benchmark. On
  the H7, the same C source took 2,171 µs and 2,425 µs in two builds that
  differ only elsewhere in the image (`c` and `c-fpu`). So only the H7's
  21% margin exceeds a swing that's been measured. Why Goose's loop is
  faster hasn't been looked at.
- **Contained faults.** A worker's out-of-bounds write ends only that
  worker, and the supervisor learns of it from `thread_wait` with the
  message. That took 478 µs on the H7, 527 µs on the WROOM and 1,693 µs on
  the S3, spawn included. After 20 faults, a normal worker still ran. C has
  nothing comparable: its fault ends the program.

## Where Goose is behind

| | S3 | WROOM | H7 |
|---|---|---|---|
| `queue_2000` (2000 messages, worker → main) | **13.0** | **18.4** | **5.2** |
| `spawn_wait` (spawn and wait for an empty worker) | **18.1** | 3.1 | 4.8 |
| `pingpong` (round trip through two queues) | 4.7 | 4.6 | 2.0 |
| `matmul_f32` | 3.0 | 3.5 | 1.07 |
| `heapsort` | 2.0 | 2.0 | 2.2 |
| `clock_1000` | 1.00 | 1.00 | 2.9 |
| `timer_idle_wake` (no worker) | 13 vs 8 µs | 17 vs 10 µs | 1 vs 2 µs (ahead) |

In absolute terms, a message costs about 22 µs on the S3 and 44 µs on the
WROOM, against C's 1.7 µs and 2.4 µs. On the H7 it's 4.8 µs against 0.9 µs.
A round trip on the S3 takes 71 µs against 15 µs.

**Hypotheses for the profiling phase.** None of these is measured yet:

- **Queues.** Each Goose message may be allocated, copied and freed, under
  a pthread mutex and condition variable. A FreeRTOS queue copies into a
  preallocated ring.
- **Spawning on the S3.** It takes 1,465 µs, against 306 µs on the
  slower-clocked WROOM. That points at memory placement: the S3 has PSRAM
  and the WROOM doesn't.
- **`matmul_f32` and `heapsort`.** Goose checks array bounds and indexes
  with `i64`, which takes two registers on these 32-bit cores. On the H7,
  software floating point dominates `matmul`, which would hide the
  difference there.
- **The H7 clock.** Goose's `micros()` goes through `clock_gettime()`. That
  converts cycles to nanoseconds, then nanoseconds to seconds and back to
  microseconds, in 64-bit divisions in software. It costs 0.75 µs a read,
  against 0.26 µs for C's direct conversion.
- **The ESP32s' idle timer wake.** `timer_every` uses `esp_timer`, whose
  callbacks run in a task. The C reference takes a GPTimer interrupt
  directly.

## Hardware the baseline leaves unused: the H7's FPU

MicroGoose's H7 build uses software floating point, as PlatformIO's board
default does. The same C built for the FPU (`c-fpu`) shows the cost:

| | `c` | `c-fpu` | ratio |
|---|---|---|---|
| `mandel_f64` | 74,956 µs | 6,961 µs | 0.093 |
| `mandel_f32` | 51,052 µs | 3,683 µs | 0.072 |
| `matmul_f32` | 5,250 µs | 607 µs | 0.116 |
| `scale_main` | 279,158 µs | 25,544 µs | 0.092 |

Floating-point work runs 8.6 to 14 times faster with the FPU. That is the
largest single gap on any board. On the S3, `f64` is 22 times slower than
`f32`, because its FPU is single-precision, in both languages.

## Multicore

The times are in [Results](results.md).

| Speedup over 1 worker | 2 workers | 4 workers |
|---|---|---|
| S3, Goose | 1.92 | 1.90 |
| S3, C | 1.94 | 1.94 |
| WROOM, C | 1.82 | 1.82 |
| H7, Goose and C | 1.00 | 1.00 (one core) |

On the S3, Goose scales across both cores as well as C does, to within
1%. A worker costs nothing measurable over the same work on main: the
1-worker run took 0.997 times as long as main on the S3, and 1.001 times on
the H7.

On the WROOM, Goose couldn't start a second worker, as the next section
explains.

## Memory and size

| | S3 | WROOM | H7 |
|---|---|---|---|
| Image (flash), Goose / C | 251 / 187 KB | 232 / 173 KB | 60 / 22 KB |
| Static RAM, Goose / C | 60 / 78 KB | 57 / 75 KB | 54 / 63 KB |
| Free heap when the suite starts, Goose / C | 8,605 / 8,666 KB | 130 / 188 KB | 363 / 420 KB |

The C suite keeps its sample buffers in static RAM, which is why its
static RAM is larger. The Goose program reserves its data stacks from the
heap before `main`: six 16 KB stacks (96 KB) on every board. The image
carries the Goose runtime, about 38 KB on the H7 and 59–64 KB on the
ESP32s, where ESP-IDF's components count too. Everything in the image
sizes comes from the build logs kept with each run.

**The WROOM can't run the suite's scaling benchmarks.**
- **What fails:** in all 5 boots, the second worker of `scale_2w` failed to
  get a data stack, with 130 KB still free (`goose runtime error: cannot
  reserve data stack address space`).
- **Why:** the ESP32 port takes a data stack from internal RAM only while
  that leaves 64 KB for ESP-IDF (`MG_INTERNAL_KEEP`). The WROOM has no
  PSRAM to spill into, and every data stack in a program has the same
  reservation. The suite has a 16 KB global, so it can't use smaller
  stacks: at 8 KB the program overflowed initializing its globals (in
  `results/dev`).
- **Where the WROOM numbers come from:** its timer and fault numbers come
  from runs of those groups alone (`--only`), on fresh boots.

## Correctness issues found while measuring

These issues are kept apart from performance, and each will be
investigated before any optimization. None has been fixed.

1. **Contained aborts keep bookkeeping that grows with every worker ever
   started.** The first contained abort cost 424 bytes on the S3 and 432
   on the H7, the same on every boot. The runtime keeps one bit per worker
   id so `thread_wait` can answer for an aborted worker. Those bits sit in
   an array sized by the highest id that aborted (`gs_aborted_add`).
   - **Hypothesis:** the array never shrinks. If so, a supervisor that
     restarts a failing worker forever grows it by one byte per 8 workers
     it has ever started: about 125 KB per million workers. To be measured.
2. **Finished workers' memory comes back late on the H7.** Free heap
   started at 362,900 bytes. It was 17 KB lower after `queue_2000`, and
   67 KB lower after `scale_4w`. When the idle task ran during the timer
   benchmarks, it came back up to 345,468 bytes. The last 17 KB, about one
   worker, stayed held to the end of the run, the same on all 5 boots.
   That's not a leak, but it raises peak use: a program that spawns a
   burst of workers needs room for the finished ones too.
3. **A WROOM spawn failed in one boot of an earlier suite version but not
   in the others** (`results/dev/…esp32-goose…`, boot 1). It failed with
   113 KB free, which the 64 KB rule above doesn't explain. To reproduce.
4. **A refused data stack shrinks every later one.** After the platform
   refuses a data stack, every region from then on is half as large
   (`gs_reserve_region`), so a program can later overflow a stack it
   would otherwise have had room for. This comes from reading the code and
   hasn't been seen in a run.

## What the baseline points to, largest gap first

1. The H7's FPU: 8.6 to 14 times on floating-point work.
2. Typed queues: 5 to 18 times C.
3. Spawning on the S3: 18 times C, and 5 times the WROOM's own time.
4. The round trip through queues: 2 to 4.7 times C.
5. Bounds-checked, `i64`-indexed loops: `heapsort` about 2 times C,
   `matmul_f32` about 3 times on the ESP32s.
6. The H7's `micros()`: 2.9 times C's read.
7. Timer wake-ups on the ESP32s, idle and busy.
8. The WROOM's memory rules: one data-stack size for every stack, and 64 KB
   held back for ESP-IDF.

Each will be profiled before it's changed, and rerun with the full suite
and the conformance tests after.
