# queue_costs, 2026-11-30

The output of `tests/stress/queue_costs.goose`, which times what a queue
message is made of, on each board, before and after the runtime's own
locks ([Optimizations](../../../../docs/benchmarks/optimizations.md#2-queues-the-runtimes-locks)).
Each was run once, and each run times everything in two rounds of 2,000.
The home folder is shown as `~`.

| log | board | built at |
|---|---|---|
| `s3-main.log` | S3 | `40e2958` (main) |
| `s3-branch.log` | S3 | `b25e5ac` (the locks) |
| `esp32-main.log` | WROOM | `40e2958` (main) |
| `esp32-branch.log` | WROOM | `b25e5ac` (the locks) |
| `h7-main.log` | H7 | `52b6bb6` (main with the realloc fix) |
| `h7-branch.log` | H7 | `b25e5ac` (the locks) |

`b25e5ac`'s code is the lock commit's (`35b265e`). They differ only in
results and docs. The program was then named `qp4.goose`, with `qp4.h`.
It's the same code as `queue_costs.goose` and `queue_costs.h`, which only
add comments.
