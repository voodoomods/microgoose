# Raw data for Optimizations, section 13: events straight to the waiting thread

Every log and run behind
[section 13](../../../../docs/benchmarks/optimizations.md#13-events-straight-to-the-waiting-thread),
taken on 2026-12-05 on the ESP32-S3 (COM5) and the WROOM-32 (COM3, `esp32`
in names), one board at a time: the other was held in its ROM bootloader,
since the two boards' GPIO4 pins are connected on this bench. In each log
the home folder is shown as `~` and MAC addresses are masked.

## Builds

Every build is `773c8c6` (main on 2026-12-05) or that revision with the
change applied before it was committed. The change's runs list
`components/microgoose/mg_hal.c` and `firmware/sdkconfig.defaults` as
dirty files in their `env.json`. main was built in a worktree of its own,
`.claude/worktrees/idle-main`, the change in `idle-wake` and the QEMU
conformance in `idle-qemu`, three paths of one length.

| name | what it is |
|---|---|
| `main` | `773c8c6` as it is |
| `after`, `final`, `full-after` | `773c8c6` with the change: the code in the section |
| `levelfix` | `773c8c6` with only the pin's level read from its register, the change's `gpio_ll_get_level()` line (built in `idle-qemu`) |
| `notify2` | `773c8c6` with only the change's line in `firmware/sdkconfig.defaults`, the second notification slot (built in `idle-qemu`) |
| `notify2-pad256`, `notify2-pad1024` | `notify2` with an unused function of 256 or 1,024 `nop`s added to `mg_hal.c` by `layout_pad.py`: it runs nowhere and only moves the code after it |
| `notify2-data256`, `notify2-data1024` | `notify2` with an unused array of 256 or 1,024 bytes in internal RAM added to `mg_hal.c` by `dram_pad.py`: it moves the static data after it and where the heap starts (WROOM only) |
| `probe` | main with the wake probe (`experiment.patch`, below) |
| `s1` | the probe and step 1: the pin's level from its register |
| `s2` | the probe and step 2 as well: a task notification for the semaphore (`EV_HAND 0` in `experiment.patch`) |
| `s3` | the probe and step 3: the event straight to the thread, whose record was on its own stack, and a fifth thread found no record free only when four were asleep |
| `final` (in `runs/`, `pins-final`) | the probe and the change: the records in four static slots in internal RAM (`experiment.patch` as it is) |
| `cnotify` | C with the probe, written with a ring and a task notification (`BP_PIN_NOTIFY 1`) |
| `cnotify-off` | the same C without the probe |

## Files

- `experiment.patch`: the probe and the experiments, against `773c8c6`.
  `wake_probe.h` goes into the runtime and into the C suite's ESP32 port
  (`components/microgoose/` and `bench/c/esp/src/`); the patch has the
  probe on (`MG_WAKE_PROBE`), MicroGoose at the change (`EV_HAND 1`) and C
  with a ring and a notification (`BP_PIN_NOTIFY 1`). `EV_HAND 0` is step
  2, and `BP_PIN_NOTIFY 0` is C's queue as the suite has it. Main with the
  probe alone is `probe-on-main.patch`, with `wake_probe.h` from
  `experiment.patch`.
- `layout_pad.py` and `dram_pad.py`: `python layout_pad.py WORKTREE N`
  adds the unused function of N `nop`s to the worktree's `mg_hal.c`, and
  `python dram_pad.py WORKTREE N` the unused array of N bytes; N = 0
  takes it out again.
- `segments.py`: prints the probe's stretches from run folders, a table
  for each board and case, in cycles. The section's tables are

      python segments.py runs/*-pins-probe runs/*-pins-s1 runs/*-pins-s2 runs/*-pins-s3 runs/*-pins-final runs/*-pins-cnotify

- `runs/`: `bench/run.py` run folders. `-pins-<build>` is `--only pins`, 3
  boots, with the probe; `-events-<build>` is `--only events`, 5 boots,
  without it; `-full-after` is the whole suite, 5 boots. The builds of
  the section's layout table (`-main`, `-notify2`, `-notify2-pad256`,
  `-notify2-pad1024`, `-notify2-data256`, `-notify2-data1024` and
  `-after`) have two runs each, 3 boots: `--only threads`, then
  `--only faults` (each run's `summary.json` names its group under
  `_meta`). Made with

      python bench/run.py --target s3 --impl goose --only events --boots 5 --dir probes/20261205-idle-wake/runs --label events-final

  and `MG_PORT` set to the board's port. main's whole-suite runs, the
  section's "before", are in `bench/results/before/` (label `main`).
- `<program>-<board>-<build>.log`: `tests/stress/<program>.goose`, made
  with `microgoose run <program>.goose --target <board> --seconds 240`
  from `tests/stress/` (`--include <program>.h` where there is one;
  `--seconds 90` for `flash_edges`).
    - `event_waiters` (new): every edge reaches exactly one waiting
      thread. Run on main too.
    - `flash_edges` (new): a pin's events while the program writes to
      flash. Run on main too, where it never finished: the S3 was reset by
      its interrupt watchdog, again and again, and the WROOM stopped with a
      cache error. `-levelfix` is main with only the pin's level read
      from its register (in `.claude/worktrees/idle-qemu`).
    - `pin_wake`, `timer_wake`, `event_prio`, `clock_costs`,
      `sync_stress`, `uart_frames` (which ends with `fails: 0` rather than
      `@pass`), and on the WROOM `heap_needs` and `low_heap`.
- `conformance-<board>-qemu-after.log`: `tests/conformance.py --emulate
  --target <board>` in QEMU (through Podman on this PC), with the change.
