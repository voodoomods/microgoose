# Raw data for Optimizations, section 10: a worker's native stack, and a stack report

Every log behind
[section 10](../../../../docs/benchmarks/optimizations.md#10-a-workers-native-stack-and-a-stack-report),
taken on 2026-12-04. In each log the home folder is shown as `~` and MAC
addresses are masked. The suite's own runs are run folders under
`bench/results/before/` and `bench/results/dev/`.

A log's name is the program, the options it was built with, and the
board: `s3` (ESP32-S3, COM5), `esp32` (WROOM-32, COM3), `h7-renode`
(STM32H743 in the emulator: its debug probe had stopped answering).
`-no-report` is `stack_use` built without `--stack-report`. Each was made
with `microgoose run` from the repository's root.

## Builds

| logs | commit | what it is |
|---|---|---|
| `low_heap-*`, `heap_needs-*`, `worker_globals-*`, `spawn_reclaim-*`, `region_shrink-*`, `abort_records-*` | `0a78d44` | the section's two commits |
| `stack_use-*-s3.log`, `stack_use-*-esp32.log` | `6aa1273` | the final code: the report keeps no copy of the stack table and counts a worker's native stack as the worker ends, and `stack_use.goose` waits for each worker to end before it asks |
| `stack_use-*-h7-renode.log`, `qnode_flow-*` | `5b709e0` | section 11's code, with `stack_use.goose` as above |
| `before-the-blocks/`, but the logs named below | `1bc11cb` (as `bccb6d9` before a rebase) | the first commit alone: a data stack is still an aligned allocation |

## merged/

The same programs on the code merged with main's Goose v2026.5
(`3ee980a`), on the two ESP32s: `stack_use` as built and with 4 KB and
2 KB native stacks, and `low_heap` with `--worker-reserve 4K` alone and
with 4 KB native stacks beside it. `stack_use-worker-stack-2k-s3-flag.log`
is the 2 KB run again at `cf2516d`, where the report marks a reading
that close to the stack's size.

## before-the-blocks/

`low_heap` on the WROOM before the section's second commit.

- `low_heap-worker-reserve-4k-esp32.log`: 8 workers of 20,932 bytes,
  taken again 20 times. It passes.
- `low_heap-worker-reserve-4k-worker-stack-{4k,6k,8k}-esp32.log`: 19, 16
  and 13 workers. Each ends with `cannot reserve data stack address
  space` when the workers are taken again.
- `*-longer-wait.log`: an experiment, not kept. A refused data stack
  waited a tick more for every task there is. It ends the same way.
- `*-heap-at-refusal.log`: the same experiment with one more line, which
  prints the heap when a data stack is refused: the bytes asked for, the
  free bytes, the largest free block, the tasks there are and the ticks
  waited. In the 4K log two threads' lines are printed into each other.
