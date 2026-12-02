# Timer wake-ups on the ESP32s, 2026-12-02

The probes, stress programs, conformance runs and experiments behind
[Optimizations, section 8](../../../../docs/benchmarks/optimizations.md#8-timer-wake-ups-on-the-esp32s).
Each log is one run, named `<program>-<board>-<build>.log`, where
`esp32` is the WROOM-32. The home folder is shown as `~`, and the boards'
MAC addresses, from the upload's output, as `xx:xx:xx:xx:xx:xx`.

| build | commit | what it is |
|---|---|---|
| `main` | `d45dd85` | main before the change |
| `first` | `76c40f2` | hardware timers, and a hand-over at every wake more than 30 µs old |
| `second` | `6192126` | `b108ffb`'s back-off, and `pin_wake.goose` |
| `third` | `277a032` | `eab216a`: the interrupt says whether a task was in the way. Stopped after the probes and the suite |
| `fourth` | `3d20542` | the clock is read only for a wake the interrupt doesn't clear |
| `after` | `d2ab934` | the change: a hand-over waits up to 100 µs, not 50 |

A name that goes on after the build (`-no-hand-over`, `-trace`, ...) is
that build with one of the experiments below. A boot's console also has
an `App version` and a `Compile time` line: those are from the
worktree's last full build, not from this one. A suite run's revision is
in its `env.json`, and a log's is in its first line (the conformance
logs have no such line: each ran right after its board's stress
programs, from the same checkout). Every build came from a
git worktree whose path has the same length (`timer-main`, `timer-work`,
`timer-vary`), which `abort_records`' numbers depend on. The probes were
built from `timer-work`'s `tests/stress`, each with its own worktree's
MicroGoose.

## The programs

- `tests/stress/timer_wake.goose` and `timer_wake.h` (new): 1,000 ticks
  of a 1 ms timer after 10 not counted, in three rounds, each tick with
  three times on one clock. `timer_wake.h`'s comment lists the ways it
  waits; `timer_wake.goose`'s comment describes each line it prints. In
  short, a `@w` line is one run: the mode (`idle`, `busy` beside one
  worker, `busy_on1` with that worker put on the program's core, `busy2`
  beside two), the way (`port` is `timer_every()` and `event_wait()`
  from Goose; `c_task`, `c_isr` and `c_gpt` are C on an `esp_timer`
  task callback, an `esp_timer` interrupt callback and a hardware
  timer), how it waits (`how 0` at its own priority, `1` one priority
  up, `2` one up with a hand-over), then which time (`disp` due to
  timestamp, `wake` timestamp to having the tick, `total` both, `back`
  due to running at its own priority again) and its lowest, median,
  99th percentile and highest in µs. `@l` lines are a fixed piece of
  work timed alone and beside a timer; `@check four_timers` runs four
  timers at once and a fifth that must be refused.
- `tests/stress/pin_wake.goose` (new): a pin's edges and a timer's ticks
  through one loop, each `@p` line 1,000 wakes. Its comment describes
  the line.
  - **The boards' GPIO4 pins are connected on this bench.** The
    `-both-boards` logs are the second step's first runs, with both
    boards running the probe at once: each saw the other's edges, so
    events come 3 µs and 502 µs apart where a board alone has them
    1,003 µs apart. `pin_listen.goose` shows the connection
    (`pin_listen-esp32-second.log`): the WROOM's GPIO4, an input that
    nothing on that board drives, counted no edge for 70 s, then 41,129
    in the 25 s the S3 ran `pin_wake.goose`
    (`pin_wake-s3-second-while-esp32-listens.log`), then none. Every
    other pin log is one board with the other's GPIO4 not driven.
  - Alone, the WROOM still has an extra edge now and then (a shortest
    gap of 6 to 500 µs in some rounds), on main as on the change.
- `pin_wake_pwm_only.goose`: `pin_wake.goose` as it first was, with no
  timer runs. On the WROOM's first build (`76c40f2`) every wake of it
  took 32 µs, idle or busy.
  `pin_wake_pwm_only_shifted.goose` adds one small function that is
  called once and has the program run one round: the same build then
  took 13 µs.
- `phase_sweep.goose` and `phase_sweep.h` (`fourth` and `after`): a
  1 kHz source started 0 to 950 µs after a scheduler tick, 50 µs at a
  time, so its events fall at one point of the tick for a run. Each `@s`
  line is 300 wakes: that point, and the fastest, median and slowest.
- `sync_stress.goose`, `qnode_stress.goose`, `spawn_costs.goose`,
  `pingpong_costs.goose`, `abort_records.goose`, `spawn_reclaim.goose`,
  `region_shrink.goose`, `clock_costs.goose`, `delay_early.goose`: as in
  sections 2 to 7.
- `conformance-<board>-<build>.log`: `tests/conformance.py`.

## The experiments

Each script changes a worktree's source for one build and is undone
after it (`git checkout`).

- `vary.py` (on `second`; `isr-dispatch` on `main`):
  - `no-hand-over`: the hardware timers alone.
  - `late-50`, `late-5`: a wake counts as late past 50 or 5 µs, not 30.
    With 5 every wake does, which is what the back-off was for.
  - `isr-dispatch`: on main, `esp_timer` may run callbacks in its
    interrupt handler, so the probe's `c_isr` way is built.
- `vary2.py` (on `fourth` and `after`): `no-hand-over` and `late-50` as
  above; `age-only` tries a hand-over at every late wake whatever its
  interrupt saw, which is the second step's rule; `held-5` is `age-only`
  with every wake counted as late.
- `vary_trace.py` (on `second`) and `vary_trace3.py` (on `fourth` and
  `after`): the
  port puts every call of its hand-over in a ring: the wake's age, what
  happened (`what`: 0 cleared by the interrupt's answer, 1 held by the
  back-off, 2 the other core isn't idle, 3 handed over, 4 timed out),
  the µs it took, and the back-off after it. Read by:
  - `hand_trace.goose` and `hand_trace.h`: 12 rounds of 1,010 ticks,
    idle and beside a worker.
  - `hand_trace_busy.goose`: 30 rounds beside a worker, with each late
    wake's timestamp.
  - `timer_wake_trace.py`: makes `timer_wake.goose` and `timer_wake.h`
    into a copy that prints the ring's records (`@R`) and every late
    tick (`@L`) after each of the port's runs.
- `vary_guard.py`: the runtime's stack check, every 100 ms in
  `esp_timer`'s task, set to another period or left out. The
  `-trace-guard-100000`, `-100037` and `-off` logs are
  `hand_trace_busy.goose` on those builds.
- `exp_globals.py`: counts where each worker's copy of the globals went,
  and can take static RAM with an array nothing uses. Its three suite
  runs are in `bench/results/dev/` (`...-globals-count...`), each with
  its `experiment.patch`.

## The suite's runs

Named in section 8: main's in `bench/results/before/`, the change's in
`bench/results/`, and the first four steps' in `bench/results/dev/`.
One of the second step's S3 runs
(`20261202T080107Z-s3-goose-6192126`) lost console output in its first
boot: 174 of `timer_idle_gap`'s 5,000 samples are missing and one line
came through cut, which the harness took for a benchmark of its own
(`ti000`). It ran again with the other board idle
(`20261202T094537Z-s3-goose-6192126`), whole.
