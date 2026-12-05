# Raw data for Optimizations, section 16: finished workers' stacks, freed as they end

Every log and run behind
[section 16](../../../../docs/benchmarks/optimizations.md#16-finished-workers-stacks-freed-as-they-end),
taken on 2026-12-05 on the ESP32-S3 (COM5), the WROOM-32 (COM3, `esp32`
in names) and the WROVER-E (COM8, `wrover` in names: the WROOM's image on
a classic ESP32 with 8 MB of PSRAM). The S3 and the WROOM ran pin programs
(the suite, `heap_needs`, `low_heap`) one at a time, the other held in its
ROM bootloader, since their GPIO4 pins are connected on this bench; no two
pin programs ran at once on any boards. In each log the home folder is
shown as `~` and MAC addresses are masked.

The probe that found the cause, on `e38087e` before section 15, is two dev
runs:
[20261205T172650Z-esp32-goose-e38087e-wrover-spawn-ram](../../dev/20261205T172650Z-esp32-goose-e38087e-wrover-spawn-ram)
(internal RAM before each spawn) and
[20261205T173202Z-esp32-goose-e38087e-wrover-spawn-refused](../../dev/20261205T173202Z-esp32-goose-e38087e-wrover-spawn-refused)
(every internal block and task at the first refused spawn), each with its
`experiment.patch`.

## Builds

main was built in a worktree of its own, `.claude/worktrees/mainb-goldwasser-f95cb2`,
the change in `angry-goldwasser-f95cb2`, and the trials of other reapers
and of the change's layout in `emula-goldwasser-f95cb2`: three paths of
one length.

| name | what it is |
|---|---|
| `main` | `e5c3555` (main on 2026-12-05, with section 15's parked threads) as it is |
| no build in the name | the change, `e53e7d1`: the reaper (`d7a8437`), the placement rule (`a47d689`), a parked thread's handle read before it parks (`259161d`), and the reaper only on boards with PSRAM (`e53e7d1`). On the S3 and the WROVER-E the last commit changes nothing |
| `259161d` | the change before its last commit: on the WROOM, the reaper at priority 9 |
| `a47d689` | the change before `259161d` |
| `a47d689-reaper<N>` | `a47d689` with the reaper's stack (`MG_REAPER_STACK`) at N bytes; for 4,096 and `2048-trace` with `patches/reaperstack.py`, which also prints the least stack the reaper had left and how many threads it joined |
| `d7a8437` | the reaper alone, before the placement rule |
| `d7a8437-placement` | `d7a8437` with `patches/dbgplace.py`: where each data stack went, and the internal RAM at a refused native stack |
| `norule` | `259161d` without the placement rule (`git apply -R patches/norule.patch`, a diff of `a47d689`) |
| `main-rule` | main with the placement rule alone, no reaper |
| `main-rule-2k` | `main-rule` with `patches/mainfoot.py`: 2,048 + 100 bytes of internal RAM held from the first spawn on, the reaper's stack and control block without the reaper |
| `main-2k` | the same build on the WROOM, where the placement rule does nothing |
| `heapwalk` | `259161d` with `patches/dumpref.py`, `dumpref_psram.py` and `dumpall.py`: every internal block and task at a refused spawn |
| `lazy` | `259161d` with `patches/lazy.py`: the reaper at priority 1, just above the idle tasks, and an ending thread at its own priority |
| `lazystatic` | `lazy` with `patches/staticreaper.py`: the reaper's stack and control block in static RAM, not taken from the heap |
| `hybrid` | `259161d` with `patches/hybrid.py` and `staticreaper.py`: an ending thread at priority 9, the reaper at priority 1 with its stack in static RAM |
| `pad<N>`, `compatpad1024` | main (`esp32-main-...`) or the change (`esp32-change-...`) with N unused `nop`s at the end of `mg_hal.c` (`patches/layout_pad.py`, section 14's), or 1,024 at the top of `mg_compat.c` (`patches/comppad.py`) |
| `tls`, `bss16` | main with a thread-local pointer, or 16 bytes of static RAM, each used by a function that runs nowhere (`patches/mainpad.py`) |
| `nowrapexit` | the change without `--wrap=pthread_exit` and its wrapper (`patches/nowrapexit.py`) |

## Files

- `patches/`: each is run from a worktree's root with the worktree as its
  argument (`python patches/lazy.py .`) and patches
  `components/microgoose/mg_compat.c`; `git checkout --
  components/microgoose/mg_compat.c` takes it out. `dumpref.py` takes its
  code from the `spawn-refused` dev run's `experiment.patch`.
- `runs/`: `bench/run.py` run folders, 5 boots each, made with

      python bench/run.py --target s3 --impl goose --boots 5 --dir probes/20261205-worker-reaper/runs

  and `MG_PORT` set to the board's port.
    - The change on the S3 and the WROOM, the whole suite:
      `20261205T210501Z-s3-goose-e53e7d1`,
      `20261205T204552Z-esp32-goose-e53e7d1` and, with `--worker-reserve
      4K --label worker-reserve-4k`,
      `20261205T205012Z-esp32-goose-e53e7d1-worker-reserve-4k`.
    - `259161d` on the S3 and the WROOM, the same way: the S3's is the
      change's code there, and the WROOM's the reaper at priority 9.
    - The `threads` group alone (`--only threads`) on the WROVER-E, of
      main, `259161d` and `norule`.
    - `lazy` and `hybrid`: the whole suite on the WROOM, and on the
      WROVER-E (`wrover-lazy`, `wrover-hybrid`), where it stopped at
      `scale_4w` in every boot.
    - The `faults` group alone (`--only faults`) on the WROOM, labelled
      by build: main and the change, each as it is (`main-faults`,
      `faults`), with 256 or 1,024 unused `nop`s at the end of
      `mg_hal.c` (`pad256`, `pad1024`), with 1,024 at the top of
      `mg_compat.c` (`compatpad1024`); main with a thread-local pointer
      (`tls`) or 16 bytes of static RAM (`bss16`); the change without
      `--wrap=pthread_exit` (`nowrapexit`). Each one's `spawn_costs` is
      the log tagged `esp32-main-<trial>` or `esp32-change-<trial>`
      (`pad0` for the build as it is).

  main's runs, the section's "before", are in `bench/results/before/`
  (label `main`, `wrover-main` on the WROVER-E). The change's WROVER-E
  runs are in `bench/results/` itself, labelled `wrover` and
  `wrover-worker-reserve-4k`: they are the board's columns in
  [Results](../../../../docs/benchmarks/results.md).
- `<program>-<board>[-<build>].log`: `tests/stress/<program>.goose`, made
  with `microgoose run <program>.goose --target <board> --seconds 300`
  from the worktree's root (`--include <program>.h` where there is one,
  `--stack-report` for `stack_use`).
    - `spawn_reclaim`: how far the free heap falls under its start while
      a loop spawns and waits.
    - `spawn_costs`: a spawn and wait, 200 times after 5, and its parts.
      On `a47d689` it aborted in the first 205 spawns, in both runs
      (`-a47d689`, `-a47d689-again`) and with the reaper's stack at
      1,536 bytes; with 2,560 or more it ran to the end, and so it did
      at 2,048 with `reaperstack.py`'s trace on (`-reaper2048-trace`,
      `python patches/reaperstack.py . 2048 trace`): the race `259161d`
      fixes depends on timing.
    - `abort_records`, `contained_aborts`, `worker_globals`,
      `region_shrink`, `sync_stress`, `qnode_stress`, `qnode_flow`,
      `event_prio`, `stack_use`, `heap_needs` and `low_heap`.
    - `region_shrink` ends with "cannot create thread" on the ESP32s, as
      its header says, in every build.
    - `low_heap` is written for a board without PSRAM: it holds workers
      until internal RAM won't take another, then lets them go and takes
      as many again 20 times. On the WROVER-E it is kept for what it
      showed (section 16, "`low_heap` on the WROVER-E"). On main it holds
      five workers and takes them again, and its end check finds 17,548
      bytes held. With the change it holds eight and is refused a native
      stack while taking them again, as `main-rule-2k` is.
- `conformance-<board>-qemu.log`: `tests/conformance.py --emulate
  --target <board> --seconds 300` in QEMU (through Podman on this PC),
  with the change (`e53e7d1`).
