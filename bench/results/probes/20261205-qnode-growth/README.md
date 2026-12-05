# Raw data: a queue node cache that grows with the backlog

The logs behind
[Optimizations, section 13](../../../../docs/benchmarks/optimizations.md#13-queues-nodes-for-a-backlog),
taken on 2026-12-05 (UTC). Each is from `microgoose run` in `tests/stress/`
or from `tests/conformance.py`, with `PYTHONPATH` set to the checkout that
built it. In each log the home folder is shown as `~`, and the ESP32s'
MAC addresses, from the upload's output, as `xx:xx:xx:xx:xx:xx`.

## Commits and file names

| commit | the node cache (`components/microgoose/mg_qnode.c`) |
|---|---|
| `932815d` | main: 8 chunks of 512 bytes on every board (section 3) |
| `9b3ff3b` | on every board, chunks that double from 512 bytes to 8 KB, up to 32 chunks and a quarter of the memory that would be free without them (`f156180`, and `9b3ff3b`'s fix to its fallback count) |
| `c8c2d20` | as `9b3ff3b`, but 8 chunks of 512 bytes on the ESP32s again, still freed with the hint the doubling chunks use |
| `c47a0bd` | as `c8c2d20`, but on the ESP32s a free looks through the chunks oldest first, as main's does. For the H7 and the Pico 2 W, `mg_qnode.c` at `c8c2d20` and `c47a0bd` is the same as at `9b3ff3b` once preprocessed (`arm-none-eabi-gcc -E -P`, compared byte for byte) |

- `-main`: `932815d`, built in a git worktree whose path is as long as
  the branch's.
- `-9b3ff3b`: an ESP32's run with the chunks that double, which
  `c8c2d20` took back.
- `-c8c2d20`: an ESP32's run at `c8c2d20`, with the hint.
- No suffix: the branch's code for that board: `9b3ff3b` on the H7 and
  the Pico 2 W, `c47a0bd` on the ESP32s.
- `-again`: the same command run a second time.
- `-emulated`: QEMU (the ESP32s), Renode (the H7), picoem (the Pico 2 W),
  each run through Podman, with `--emulate`.

Boards: S3 on COM5 and WROOM on COM3 (`MG_PORT`), Pico 2 W on COM9, H7 on
its ST-Link. One board command ran at a time.

## Commands

```bash
microgoose run qnode_flow.goose --target T --include qnode_stress.h --seconds 300
microgoose run qnode_stress.goose --target T --include qnode_stress.h --seconds 300
microgoose run sync_stress.goose --target T --include sync_stress.h --seconds 300
microgoose run worker_globals.goose --target T --seconds 300
microgoose run low_heap.goose --target esp32 --include low_heap.h --seconds 300
microgoose run pingpong_costs.goose --target T --include pingpong_costs.h --seconds 300
python tests/conformance.py --target T --emulate
```

Each log's first line is the command it ran.

## `qnode_flow`: where `queue_2000`'s nodes come from

`queue_2000`'s pattern 17 times after boot; the cache keeps its chunks
from one run to the next. Times in µs.

| board | code | median | fastest to slowest | nodes from `malloc` a run | runs with none | the cache at the end |
|---|---|---|---|---|---|---|
| Pico 2 W | main's cache (`d015231`, [20261205-pico-crc-queue](../20261205-pico-crc-queue/qnode_flow.log)) | 9,330 | 9,132–9,868 | 770–987 | 0 | 8 chunks, 4 KB |
| Pico 2 W | branch | 6,198 | 6,108–6,322 | 0 | 17 | 8 chunks, 40,448 bytes |
| H7 | main | 4,326 | 4,039–4,484 | 1,360–1,744 | 0 | 8 chunks, 4 KB |
| H7 | branch | 2,626 | 2,611–2,694 | 0 | 17 | 11 chunks, 65,024 bytes |
| S3 | main | 2,814 | 2,734–5,299 | 0–268 | 14 | 8 chunks, 4 KB |
| S3 | `9b3ff3b` | 2,781 | 2,741–3,541 | 0 | 17 | 8 chunks, 40,448 bytes |
| S3 | `c8c2d20` | 2,838 | 2,782–5,870 | 0–434 | 16 | 8 chunks, 4 KB |
| S3 | branch | 2,838 | 2,739–5,697 | 0–444 | 10 | 8 chunks, 4 KB |
| WROOM | main | 2,665 | 2,626–3,845 | 0 | 17 | 3 chunks, 1.5 KB |
| WROOM | `9b3ff3b` | 2,707 | 2,593–3,645 | 0 | 17 | 6 chunks, 24,064 bytes |
| WROOM | `c8c2d20` | 2,801 | 2,637–11,435 | 0–675 | 10 | 8 chunks, 4 KB |
| WROOM | branch | 2,860 | 2,574–6,678 | 0–332 | 15 | 8 chunks, 4 KB |

- **One core.** On the Pico 2 W and the H7 every run on main took most
  of its nodes from `malloc`; with the chunks that double, none did, and
  every run was faster than main's fastest. The cache grew over the
  first runs and held 40 and 65 KB after the last.
- **Two cores.** On the ESP32s few runs needed more than main's cache:
  three of the S3's 17 and none of the WROOM's. With the chunks that
  double, one run on each (the 11th) took the cache from 1.5 KB to
  40 KB on the S3 and to 24 KB on the WROOM, and was the slowest of its
  17 (3,541 and 3,645 µs). The medians moved by 33 and 42 µs, one each
  way.
- **Main's cache again** (`c8c2d20`, `c47a0bd`): in each run the 11th
  had the backlog, filled the 4 KB and took 255 to 444 nodes from
  `malloc`, as main's S3 run did in its 12th. After it, the S3 at
  `c47a0bd` took 1 to 27 in each of the six runs left, and the WROOM at
  `c8c2d20` 5 to 675 in each; the WROOM at `c47a0bd` took 8 in one. The
  WROOM's median at `c47a0bd`, 2,860 µs, is 7% above main's 2,665 with
  main's free: each log is one boot, and in the suite the boots' medians
  of `queue_2000` spread from 2,729 to 2,967 µs on the WROOM.

## `qnode_stress`

Passes on every board and in every emulator it ran in. Its bursts send
messages until the cache takes no more chunks, then 100 more:

| log | burst 1: messages, from `malloc` | burst 2 | cache at the end | free heap at the start, at the end |
|---|---|---|---|---|
| `qnode_stress-pico2w.log` | 3,157, 101 | 3,157, 101 | 23 chunks, 109,568 bytes | 451,060, 341,308 |
| `qnode_stress-h7.log` | 3,157, 101 | 3,157, 101 | 23 chunks, 109,568 bytes | 464,796, 355,044 |
| `qnode_stress-h7-emulated.log` | 3,157, 101 | 3,157, 101 | 23 chunks, 109,568 bytes | 464,796, 338,516 |
| `qnode_stress-s3-9b3ff3b.log` | 166, 36 | 804, 101 | 19 chunks, 77,312 bytes | 8,713,791, 8,635,711 |
| `qnode_stress-esp32-9b3ff3b.log` | 213, 3 | 979, 101 | 16 chunks, 55,808 bytes | 238,356, 181,796 |
| `qnode_stress-esp32-emulated-9b3ff3b.log` | 272, 61 | 1,038, 101 | 16 chunks, 55,808 bytes | 238,356, 181,796 |
| `qnode_stress-s3-c8c2d20.log` | 127, 101 | 127, 101 | 8 chunks, 4,096 bytes | 8,714,079, 8,709,255 |
| `qnode_stress-s3-emulated-c8c2d20.log` | 118, 101 | 118, 101 | 8 chunks, 4,096 bytes | 8,714,167, 8,709,543 |
| `qnode_stress-esp32-c8c2d20.log` | 132, 101 | 132, 101 | 8 chunks, 4,096 bytes | 238,648, 233,832 |
| `qnode_stress-esp32-emulated-c8c2d20.log` | 119, 101 | 119, 101 | 8 chunks, 4,096 bytes | 238,648, 233,832 |
| `qnode_stress-s3.log` | 128, 101 | 128, 101 | 8 chunks, 4,096 bytes | 8,714,079, 8,709,263 |
| `qnode_stress-s3-emulated.log` | 132, 101 | 132, 101 | 8 chunks, 4,096 bytes | 8,714,167, 8,709,351 |
| `qnode_stress-esp32.log` | 131, 101 | 131, 101 | 8 chunks, 4,096 bytes | 238,656, 217,356 |
| `qnode_stress-esp32-again.log` | 132, 101 | 132, 101 | 8 chunks, 4,096 bytes | 238,656, 233,848 |
| `qnode_stress-esp32-emulated.log` | 117, 101 | 117, 101 | 8 chunks, 4,096 bytes | 238,656, 233,828 |

- **The share.** On the Pico 2 W and the H7 the cache stopped at
  109,568 bytes: the next chunk, 8 KB, would have made it more than a
  quarter of the memory that would be free without it. That is what one
  burst of 3,000 messages leaves taken until reset. On the ESP32s the
  share counts internal RAM only.
- **Burst 1 on the ESP32s** ended early, and most of its 100 more still
  came from the cache. By the code: a chunk refused while the sizes part
  had its six threads' stacks out leaves the next 64 nodes the cache
  can't give to `malloc` before it looks at the heap again, and the first
  of those ends the loop. Which refusal it was isn't logged.
- **`qnode_stress-esp32.log`** passed, but ended 21,300 bytes under its
  start, where the WROOM's other runs ended 4,808 to 4,828 under: by
  the amount, a finished worker's 16 KB native stack and its task, which
  ESP-IDF frees only when an idle task next runs (`mg_compat.c`). The
  same command again (`-again`) ended 4,808 under.

## The other stress programs

| program | Pico 2 W | H7 | WROOM | S3 |
|---|---|---|---|---|
| `sync_stress` | pass (board) | pass (Renode) | pass (QEMU) | pass (QEMU) |
| `worker_globals` | pass, heap back to the byte (board) | pass, back to the byte (Renode) | pass, 616 bytes lower (QEMU) | pass, 516 lower (QEMU) |
| `low_heap` | — | — | pass, 804 lower (QEMU) | — |
| `pingpong_costs` | doesn't build | pass (Renode) | pass (QEMU) | pass (QEMU) |

The ESP32 columns are `c47a0bd`'s logs (no suffix). `worker_globals`
allows up to 4,200 bytes lower: the cache may take a 512-byte chunk
during the rounds (516 with the heap's own header), and a 96-byte
semaphore stays for each wait that went on at once. `low_heap` ended 804
bytes lower at `c47a0bd`, 384 at `c8c2d20` and 1,412 at `9b3ff3b`.

- `low_heap` opens a UART on the WROOM's pins, so it runs there only.
- `pingpong_costs` doesn't build for the Pico 2 W: `pingpong_costs.h`
  calls `xSemaphoreCreateBinaryStatic`, and the port's FreeRTOS config
  has `configSUPPORT_STATIC_ALLOCATION` 0. It hasn't run there before
  either.
- The `-9b3ff3b` WROOM logs from QEMU passed too: `sync_stress`,
  `worker_globals` (1,028 bytes lower at the end, one 1 KB chunk),
  `low_heap` (1,412 lower) and `pingpong_costs`. So did the `-c8c2d20`
  logs on both ESP32s, `worker_globals` back to the byte.

## The ESP32 experiments: the hint and where the code lands

Section 13's runs of the `threads` group alone are in `bench/results/dev/`,
5 boots each on the S3 and 10 on the WROOM:

```bash
python bench/run.py --target T --impl goose --boots N --only threads --dir dev --label LABEL
```

| run folder (`bench/results/dev/`) | code |
|---|---|
| `20261205T063454Z-s3-goose-932815d-main-threads` | main |
| `20261205T064108Z-s3-goose-932815d-main-pad180-threads` | main, with `python setpad_qnode.py components/microgoose/mg_qnode.c 180` |
| `20261205T063027Z-s3-goose-c8c2d20-c8c2d20-threads` | `c8c2d20` |
| `20261205T065302Z-s3-goose-c8c2d20-variant-threads` | `c8c2d20`, with `python variant_free.py components/microgoose/mg_qnode.c`: the ESP32s' free without the hint, as `c47a0bd` has it |
| `20261205T065008Z-esp32-goose-932815d-main-threads-wroom` | main |
| `20261205T064754Z-esp32-goose-c8c2d20-c8c2d20-threads-wroom` | `c8c2d20` |
| `20261205T065526Z-esp32-goose-c8c2d20-variant-threads-wroom` | `c8c2d20`, without the hint |

`nm-s3-*.txt` are `xtensa-esp32s3-elf-nm -n -S` of the S3's firmware in
three of those runs. `python place_check.py nm-s3-main-pad180.txt
nm-s3-c8c2d20.txt` counts the functions in flash after `mg_qnode_free` at
`c8c2d20` that sit at the same address with main's padding: 804 of 808,
and with `nm-s3-main.txt`, none (804 of them are 180 bytes on at
`c8c2d20`).

The suites at `c8c2d20` on both ESP32s, and at `9b3ff3b` on both, are in
`bench/results/dev/` too, with `c8c2d20` or `9b3ff3b` in their names.

## Conformance

- **Pico 2 W, picoem (`9b3ff3b`):** 22 of 22.
  `23_mandelbrot_threads` timed out at `--seconds 180` and passed alone at
  600 (`conformance-pico2w-emulated-23_mandelbrot_threads.log`), in
  224 s; the boards page says it takes about 4 minutes there.
- **H7, Renode (`9b3ff3b`):** 22 of 22. At the default 60 s, `10_sudoku`
  timed out; alone with `--seconds 180` it passed in 87 s
  (`conformance-h7-emulated-10_sudoku.log`). The earlier Renode logs in
  `bench/results` have it at 58 to 62 s, and this run shared the PC
  with ESP-IDF builds.
- **S3, QEMU (`c47a0bd`):** 24 of 24 run, and `02_memory` skipped (a
  1.2 MB array in one of 10 data stacks). Also at `c8c2d20`
  (`conformance-s3-emulated-c8c2d20.log`).
- **WROOM, QEMU (`c47a0bd`):** 21 of 21 run, and four skipped that don't
  fit its 300 KB of RAM: `02_memory`, `21_raytrace`, `22_image_filters`
  and `25_serialize`. Also at `c8c2d20`
  (`conformance-esp32-emulated-c8c2d20.log`).
