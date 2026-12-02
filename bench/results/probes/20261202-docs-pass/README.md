# Runs behind the docs pass of 2026-12-02

Small runs made to check statements in the docs against main (`2d8e795`,
whose firmware code is `c704e27`'s). The home folder is shown as `~` and
MAC addresses are masked.

- `conformance-esp32-defaults.log`: on the WROOM-32, the three samples
  `tests/conformance.py` gives 8 KB data stacks (03_strings,
  23_mandelbrot_threads, 32_pool_worker_snapshots) at the default 16 KB,
  and 25_serialize, which it skips there, at 8 KB (`conf_try.py` is the
  change to the runner for this). All four still fail: the first three
  with `cannot reserve data stack address space`, so they still need
  `--reserve 8K` on that board.
- `25_serialize-esp32-reserve-8K.console.txt`: that sample's console on
  the WROOM at 8 KB. It ends in a `LoadProhibited` panic at address
  `0xa5a5a5a5`, the data stack guard's fill byte: a stack overflowed and
  the program read past its end.
- `25_serialize-s3-reserve-8K.log` and `25_serialize-s3-reserve-12K.log`:
  the same sample on the S3, where PSRAM lets either size fit. At 8 KB it
  ends in the same panic, and at 12 KB it passes. So one of its 26 stacks
  needs more than 8 KB, and 26 of 12 KB don't fit in the WROOM's 300 KB.
- `hello-s3-main.log`: `examples/hello.goose` on the S3, for the output
  shown in Getting started.
