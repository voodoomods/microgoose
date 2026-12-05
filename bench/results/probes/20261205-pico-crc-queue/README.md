# Raw data: why `crc32` and `queue_2000` are behind C on the Pico 2 W

The probe logs behind the look at the Pico 2 W's two unexplained losses
in the published runs `20261205T031932Z-pico2w-goose-beedaba` and
`20261205T031611Z-pico2w-c-beedaba`, taken on 2026-12-05 (UTC). Every
log is from the Pico 2 W (RP2350, 150 MHz, one core used), COM9, made with
`microgoose run` from `tests/stress/`, with `PYTHONPATH` set to the
checkout so that it builds the checkout's code. In each log the home
folder is shown as `~`.

In short:

- **`crc32`** (6,889 µs against 5,904): Goose's `for k in 8` counts in an
  `int64_t`, and with that GCC 14.2 counts the bits up and compares
  instead of counting down: one instruction and one cycle more a bit.
  The same C with an `int64_t` bit counter takes as long as Goose's.
- **`queue_2000`** (9,209 µs against 6,939, and spread over 1.7 ms): on
  one core most of the 2,000 messages wait at once, the queue node cache
  holds 128, and 770 to 987 nodes a run come from `malloc`, which costs
  about 3.6 µs more a node here, most of it the lock newlib's `malloc`
  takes. With the cache able to hold the backlog, `queue_2000` took
  6,215 µs, 0.90 of C's, at the price of 45 KB more memory kept.

## Builds

| logs | commit | what it is |
|---|---|---|
| `crc_costs.log` | `81080b2` | `crc_costs.goose` with `crc_costs.h` |
| `qnode_flow.log`, `queue_costs.log`, `alloc_costs.log` | `d015231` | the published runs' code (nothing under `ports/`, `components/`, `microgoose/` or `bench/goose` changed since `beedaba`) |
| `qnode_flow_chunks_128.log` | `d015231` with `qnode_chunks_128.patch` | the node cache allowed 128 chunks of 512 bytes (64 KB) instead of 8 |
| `qnode_flow_chunk_8k.log` | `d015231` with `qnode_chunk_8k.patch` | the node cache's 8 chunks made 8 KB each (64 KB) instead of 512 bytes |

The patches, kept here, were applied to `components/microgoose/mg_qnode.c`
for those builds only; the code has neither.

## Commands

```bash
microgoose run crc_costs.goose --target pico2w --include crc_costs.h --seconds 40
microgoose run qnode_flow.goose --target pico2w --include qnode_stress.h --seconds 40
microgoose run queue_costs.goose --target pico2w --include queue_costs.h --seconds 30
microgoose run alloc_costs.goose --target pico2w --include alloc_costs.h --seconds 30
```

`alloc_costs.h` builds on the Pico through its non-ESP32 branch, the
H7's: its `__malloc_lock` is `mg_rp2350.c`'s there, and `ac_board()`
returns 2, as on the H7.

## `crc32`: a 64-bit loop counter, one cycle a bit

`crc_costs.log`, three rounds, the median of 15 in µs, the same in every
round, and the same CRC (2263583667, the suite's) in every line:

| variant | median |
|---|---|
| Goose, the suite's `crc32` | 6,780 |
| C as `bench/c`: `int` counters | 5,905 |
| C, the bit counter (`for k in 8`) an `int64_t`, nothing else | 6,780 |
| C, both counters `int64_t`, as Goose's C has them | 6,780 |

- In C with `int` counters, GCC 14.2 counts the 8 bits down and branches
  on the flags: 5 instructions a bit (`sbfx`, `ands`, `subs`, `eor`,
  `bne`). With an `int64_t` bit counter it counts up and compares:
  `adds` and `cmp r, #8` in place of `subs`, 6 a bit. The outer counter's
  width changes nothing: both count a pointer. The same function compiled
  apart (`-O2 -mcpu=cortex-m33`, the port's flags) gives the same two
  loops.
- 875 µs over 131,072 bits at 150 MHz is 1.00 cycle a bit: the one
  instruction.
- The suite took 6,889 µs, 109 µs more than this probe's Goose. In the
  suite's ELF the counter is in `ip`, a high register, so its add and
  compare are 32-bit instructions (`add.w`, `cmp.w`) and the inner loop
  is 20 bytes; here it's in `r1`, and the loop is 16 bytes, as C's
  `int64_t` variant's. What those 4 bytes cost isn't measured apart.
- On the other boards the counter's width doesn't show. Compiled apart
  with each board's GCC, both widths give the same inner loop on the
  ESP32s (GCC 15.2: Xtensa's zero-overhead `loop` instruction counts), and
  on the H7 (GCC 7.2) both branch on every bit and the `int64_t` one adds
  one instruction of seven, on a core that issues two at a time. Those
  were compiles, not board runs.

## `queue_2000`: nodes from `malloc` when the cache is full

`qnode_flow` runs `queue_2000`'s pattern 17 times. With the published
code (`qnode_flow.log`):

- Every run filled the node cache (8 chunks of 512 bytes: 128 nodes of
  32 bytes), and 770 to 987 of its 2,000 nodes came from `malloc`. With
  one core, the worker keeps the CPU while main waits at the same
  priority, so most messages wait at once.
- The time follows that count: 9,132 µs with 772 nodes from `malloc`,
  9,868 with 987. A least-squares line through the 17 runs is
  3.58 µs a node (r = 0.937), and 6,362 µs at none.

What a node costs (`alloc_costs.log`, `queue_costs.log`, ns a pair, the
range over the rounds):

| | ns |
|---|---|
| `malloc` and `free` of 32 bytes, one after the other | 3,654–3,966 |
| newlib's lock around each: `vTaskSuspendAll` and `xTaskResumeAll` (`mg_rp2350.c`) | 1,394–1,421 |
| a node from the cache, and back | 882–916 |
| a message from the worker to main (`queue_cross_thread`) | 4,656–4,939 |

`malloc` and `free` each take the lock, so the lock is about 2.8 µs of
the 3.7 to 4.0.

The cache made to hold the whole backlog:

| `qnode_flow`, 17 runs | median µs | range | from `malloc` | chunks at the end |
|---|---|---|---|---|
| published code: 8 chunks of 512 B | 9,330 | 9,132–9,868 | 770–987 | 8 |
| 8 chunks of 8 KB (`qnode_chunk_8k.patch`) | 6,365 | 6,245–6,476 | 0 | 6 (48 KB) |
| 128 chunks of 512 B (`qnode_chunks_128.patch`) | 11,565 | 7,745–13,495 | 0 | 101 (50.5 KB) |

- With 8 KB chunks no node came from `malloc`, and every run was faster
  than C's `queue_2000` (6,935 to 6,948 µs): the gap and the spread both
  went with the fallback. The cache kept 48 KB after the first run, which
  it keeps until reset. C's 2,000-deep FreeRTOS queue holds 32 KB. A
  chunk of 8 KB holds 256 nodes, so 6 chunks mean that more than 1,280
  and at most 1,536 nodes were out at once.
- With 128 small chunks no node came from `malloc` either, but the runs
  got slower as chunks were added: 7,745 to 7,946 µs with 27 to 30
  chunks, 11,511 to 11,714 with 87, 13,259 to 13,495 with 101. `mg_qnode_free`
  finds a node's chunk by going through the chunk table one entry at a
  time, so each free costs more with each chunk. The backlog, and with it
  the chunk count, grew from run to run; that main's slower frees let it
  grow is a reading of the code, not measured.

### In the suite

The suite, 5 boots, with `qnode_chunk_8k.patch` and without it, at
`81080b2`: `bench/results/dev/20261205T035142Z-pico2w-goose-81080b2-qnode-chunk-8k`
(with its `experiment.patch`) and
`bench/results/dev/20261205T035545Z-pico2w-goose-81080b2-qnode-control`,
beside the published runs. `queue_2000` in µs, over the 75 samples:

| | published Goose (`beedaba`) | control (`81080b2`) | 8 KB chunks | C (`beedaba`) |
|---|---|---|---|---|
| median | 9,209 | 9,233 | 6,215 | 6,939 |
| fastest to slowest | 8,974–10,654 | 8,972–10,492 | 6,078–6,353 | 6,935–6,948 |
| boots' medians | 9,152–9,641 | 9,205–9,251 | 6,192–6,238 | 6,938–6,940 |
| ÷ C | 1.33 | 1.33 | 0.90 | |

- The control is the published code built again: its medians are the
  published run's within 24 µs on `queue_2000` and 1 µs on everything
  else but `fault_contained` (989 against 980).
- Every other benchmark's median with the patch is the control's within
  2 µs. Every result matches C's.
- The free heap at the end of each boot was 45,040 bytes lower than the
  control's (292,084 against 337,124): the cache kept 6 chunks of 8 KB
  (49,200 bytes with their heap headers) where it kept 8 of 512 bytes
  (4,160).
- In 4 of the patch's 5 boots, and 2 of the control's, the free heap
  printed right after `queue_2000` was 16,520 bytes lower still, and back
  by the boot's end: about a worker's 16 KB stack and its task, not yet
  freed. That it was the worker is a guess from the size.

## What a fix would cost or gain

None of these is made; each needs the conformance and stress tests and
the suite on every board before it could be.

**`crc32`.** A 32-bit counter in the generated C for a `for` over a
constant range that fits, such as `for k in 8`. The values are the same
in either width, so the program means the same. Goose's compiler emits
every counter as `gs_i64`, so the change belongs there, or in a rewrite
of the generated C by `microgoose/core.py`, as `plain_sums` rewrites the
sums in blocks: a pattern match on generated code, which has to refuse a
counter the loop body writes. The probe puts the gain at 6,780 to 5,905
µs, C's own loop; in the suite at up to 985 µs, if the 109 µs of the
register choice goes with it. The ESP32s would gain nothing (their loops
are the same either way). `heapsort`'s 1.52 comes from 64-bit indexes
too ([Optimizations, section 6](../../../../docs/benchmarks/optimizations.md#6-indexed-loops-matmul_f32-and-heapsort)),
but those are computed, not counted over a constant range, so this
wouldn't reach them.

**`queue_2000`.** The whole gap, and most of its spread, is the nodes that
the cache can't hold. Three ways to that, of which only the first was
measured:

- *Bigger chunks* (`qnode_chunk_8k.patch`): `queue_2000` at 0.90 of
  C's time, as above. It costs memory: 45 KB more held until reset in
  this suite, on a board with 520 KB and no PSRAM. And by the code, each
  message size's first message takes a whole 8 KB chunk, so a program
  that sends messages of three sizes would hold 24 KB after three
  messages (not measured).
- *Small chunks, found in one step on a free:* the 128-chunk run shows
  that more chunks of 512 bytes hold the backlog too, at about what it
  needs, but `mg_qnode_free`'s scan of the chunk table makes each free
  slower with each chunk. A free that finds a node's chunk without the
  scan (chunks from one reserved region, or a mark in the node) would
  keep the growth in 512-byte steps. Not measured. `mg_qnode.c` is shared
  by every port.
- *A cheaper `malloc` lock on this port:* the lock is about 2.8 µs of a
  `malloc` and `free`'s 3.7 to 4.0. Masking interrupts costs 0.23 µs a
  pair here (`alloc_costs`), but it would keep interrupts off for the
  whole of newlib-nano's search of its free list. Not measured; it would
  change every `malloc` of every program, not only queue nodes.

The H7's `queue_2000`, 2.3 times C's, is the same mechanism (1,360 to
1,616 of 2,000 nodes from `malloc`,
[Optimizations, section 3](../../../../docs/benchmarks/optimizations.md#3-queues-the-message-nodes)),
so the first two would likely help there too. Not run on the H7.
