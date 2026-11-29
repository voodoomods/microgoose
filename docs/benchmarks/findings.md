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

## Rust against C

Rust runs on [Embassy](https://embassy.dev): async tasks on a cooperative
executor, with no RTOS. [Methodology](methodology.md#rust-benchrust) lists
how it differs from C. Each board has 5 boots at `ba8db73`, and every
result matches C's.

**Tasks and channels.** Embassy's are far cheaper than FreeRTOS tasks and
queues, on every board:

| Rust ÷ C | S3 | WROOM | H7 |
|---|---|---|---|
| `spawn_wait` | 0.05 (4 vs 81 µs) | 0.04 (4 vs 98 µs) | 0.01 (1 vs 94 µs) |
| `pingpong` | 0.40 | 0.33 | 0.25 |
| `queue_2000` | 0.57 | 0.49 | 0.30 |

Starting a task reuses a slot in a static pool, and a channel is a ring
in static memory. Nothing is allocated, and no context switch takes place
between tasks on one core. This is what makes Embassy's model cheap
(explanation, not profiled). The cost is preemption: a task that doesn't
await holds its core.

**Timer wake-up beside a busy worker.** The busy worker yields every 4,096
iterations. The program then has its tick after 261 µs on the S3, 288 µs
on the WROOM and 32 µs on the H7. That's ahead of C, which waits for the
1 ms time slice, but behind MicroGoose on the WROOM and the H7 (17 and
4 µs). The figure follows how often the worker yields, which the
programmer chooses.

**Floating point on the H7.** Rust uses the hardware FPU, which is the
default for its target, so it runs with `c-fpu`, not `c`. For example,
`mandel_f64` takes 7,000 µs, against 6,961 for `c-fpu` and 74,956 for `c`.

**Where Rust is behind C.**

| Rust ÷ C | S3 | WROOM | H7 |
|---|---|---|---|
| `matmul_f32` | 2.58 | 2.52 | 1.03 against `c-fpu` |
| `heapsort` | 1.51 | 1.47 | 1.16 |
| `mandel_f32` | 1.18 | 1.26 | 1.05 against `c-fpu` |

`matmul_f32` and `heapsort` index arrays in their inner loops. Rust checks
those indexes unless it can prove them in range, which would explain the
gap (hypothesis, not profiled). The C build doesn't check them, and Goose
does: Goose is at 3.0 and 2.0 on the S3.

**`crc32`.** On the H7, Rust took 268 µs against C's 2,171. LLVM
recognized the bit-by-bit CRC loop and replaced it with a 256-entry lookup
table: the ELF holds `.L.crctable`, whose entries are the standard CRC-32
table's. GCC doesn't do this, and neither does espup's Xtensa LLVM, which
has no such table in the ESP32 builds. There Rust is at 0.89, level with
Goose.

**Multicore.** On the S3, Rust's 2 workers took 0.51 times as long as
one, against C's 0.52. On the WROOM, where Goose can't run a second
worker, Rust and C are level at 0.55.

**Size.**
- **Image:** Rust's is smaller than C's on the ESP32s (102 KB against
  187 KB on the S3), since there is no ESP-IDF. On the H7 it's larger
  (46 KB against 22 KB).
- **Static RAM:** larger everywhere (116 KB against 78 KB on the S3).
  Everything is static: the 2,000-message channel alone is 32 KB, and
  there is no heap.

## Correctness issues found while measuring

These issues were investigated after the baseline, apart from any
performance work. The probes are in
[`tests/stress/`](https://github.com/voodoomods/microgoose/tree/main/tests/stress),
and the runs are in
[`bench/results/correctness/`](https://github.com/voodoomods/microgoose/tree/main/bench/results/correctness).
One was fixed in the H7 port. One has a fix in the ESP32 port that these
runs can't confirm. One is in the Goose runtime, and a report for upstream
is drafted. One doesn't happen on MicroGoose.

1. **Contained aborts keep memory (Goose runtime, not fixed here).** The
   runtime keeps a bit for each aborted worker's id and a record holding
   the abort's message. On the H7 (`abort_records.goose`):

   | Case | Heap kept |
   |---|---|
   | 200 aborts, each waited with `thread_wait(id, why)` | 0 bytes |
   | 50 aborts, each waited with plain `thread_wait(id)` | 8,536 bytes (about 171 each) |
   | 50 aborts nobody waits for | 8,152 bytes (about 163 each) |
   | One abort after 4,000 / 8,000 / 12,000 / 16,000 spawns | 496 / 512 / 1,024 / 0 bytes |

   - **Messages.** Only a wait that asks for the message frees it. A
     supervisor should wait with `thread_wait(id, why)`.
   - **Bits.** The bit array is sized by the highest aborted id and never
     shrinks: one bit for every worker ever started, about 125 KB per
     million. The steps above are its doubling.
   - **Spawning in a burst.** `thread_spawn_contained` can't report that a
     thread failed to start. 50 spawned in a row without waiting ended the
     program with `cannot create thread`.

   The runtime is generated by upstream Goose (v2026.4), so the fix
   belongs there.
2. **Finished workers' memory came back late on the H7 (fixed).** A
   finished worker's task was deleted only at the next spawn or when the
   idle task ran, so a burst of workers held their memory after it was
   waited for. Now `thread_wait`'s wake deletes them too.
   - **Memory.** In the full suite, 5 boots each, the lowest free heap
     went from 296,112 bytes (after `scale_4w`) to 345,520, and the end
     from 345,036 to 361,584. It starts at 362,924. One finished worker,
     about 17 KB, can still be held. `thread_wait` can wake before the
     worker it waits for has marked itself done, and then that worker is
     freed at the next wait, spawn or idle run. That happened after
     `queue_2000` in every boot and after `spawn_wait` in one.
   - **Cost.** The other 16 benchmarks' medians moved by 0.3% or less.
     Two moved more. `pingpong` is timed in whole microseconds, so its
     mean shows the change better than its median, which went from 16 to
     17:

     | | before | after |
     |---|---|---|
     | `queue_2000` median | 9,648 µs | 9,746 µs (+1.0%) |
     | `pingpong` mean | 16.39 µs | 16.68 µs (+1.8%) |

     In runs of the threads group alone, with and without the change,
     `pingpong`'s mean went from 16.37 to 16.80 µs. Padding the unchanged
     build with 2, 6 or 12 nops moved it to 16.34, 16.35 and 16.59 µs, so
     code placement alone accounts for up to 0.25 µs of that.
3. **A WROOM spawn failed in some boots (fix added, not confirmed).** It was reproduced in 2
   of 12 boots of the suite, in `spawn_wait` with 130 KB free.
   - **Cause.** `thread_wait` returns once a worker is done, but ESP-IDF
     frees a task that deleted itself only when an idle task next runs.
     Spawning and waiting 1,000 times (`spawn_reclaim.goose`), the free
     heap before a spawn was sometimes 16.5 KB or 33 KB lower: one or two
     finished workers still held. That left less than a 16 KB data stack
     plus the 64 KB kept for ESP-IDF, so the spawn was refused.
   - **Fix.** The port now lets the idle tasks run, for up to five ticks,
     before it refuses a data stack. That path only runs when the spawn
     would otherwise have ended the program. The exit line says how many
     data stacks waited.
   - **After.** No boot failed in `spawn_wait` in two runs of 12 boots
     with the fix. Every boot still stops at `scale_2w`, the limit above.
     In the first run, 2 or 3 spawns in 9 of the boots took 400 to 591 µs,
     where the rest took about 310. In the second, the counter showed
     that no spawn before `scale_2w` waited, and no spawn was that slow.
   - **What isn't shown.** So in these builds the failure didn't happen
     even where the retry wasn't needed. Each build places code
     differently and shifts the timing: `spawn_wait`'s median was 306,
     310 and 325 µs in the three runs. The retry covers the cause the probe
     measured, but these runs don't prove that it's what prevented the
     failure.
4. **A refused data stack doesn't shrink later ones on MicroGoose.** The
   runtime retries a refused region at half the size only above
   `GS_REGION_MIN`, 1 MB. MicroGoose's data stacks are 16 KB, so the first
   refusal ends the program instead (`region_shrink.goose`). The suspected
   overflow can't happen.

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
