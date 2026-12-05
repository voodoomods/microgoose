# Raw data for Optimizations, section 11: events ahead of the workers

The logs behind
[section 11](../../../../docs/benchmarks/optimizations.md#11-events-ahead-of-the-workers),
taken on 2026-12-04 at `5b709e0`. In each log the home folder is shown as
`~` and MAC addresses are masked. The suite's runs with `--prio-up` and
`--busy` are run folders under `bench/results/priority/`.

- `event_prio-s3.log`, `event_prio-esp32.log`:
  `tests/stress/event_prio.goose` on the ESP32-S3 (COM5) and the WROOM-32
  (COM3), made with `microgoose run` from the repository's root. Each
  `@p` line is one run: the level (`up`), the workers spinning (`busy`),
  then the fastest wake, the median, the 99th percentile and the slowest
  in µs, and how many of the 1,000 took 100 µs or more.
- `event_prio-h7-renode.log`: the same on the STM32H743 in Renode, whose
  debug probe had stopped answering. Renode's clock moves 1 ms at a time,
  so every wake reads as 0 or 1,000 µs and the test's 100 µs rule can't
  pass there (`@fail wrong 3`, one for each run one step up). What the
  log shows is that the program gets every tick, in order, at both
  levels, and that `task_priority(1)` returns 1.
- `merged/`: `event_prio` on both ESP32s again, on the code merged with
  main's Goose v2026.5 (`3ee980a`).
