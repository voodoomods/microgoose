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
  affected. It is a separate defect, fixed since by
  `ports/stm32h7/forceinclude.py`.
