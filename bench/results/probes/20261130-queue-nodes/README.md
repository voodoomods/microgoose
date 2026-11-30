# Queue node cache, 2026-11-30

The probes, stress programs and conformance runs behind
[Optimizations, section 3](../../../../docs/benchmarks/optimizations.md#3-queues-the-message-nodes).
Each log is one run, named `<program>-<board>-<build>.log`. The home
folder is shown as `~`.

| build | commit | built from |
|---|---|---|
| `main` | `c11151a` | worktrees `perf-before` (S3, WROOM) and `h7-before` (H7) |
| `v1` | `e74ea37`, the cache's first version | worktrees `perf-qnodes` (S3, WROOM) and `h7-qnodes` (H7) |
| `v2` | `8fa701f`, with cheaper fallbacks | worktrees `perf-qnodes` (S3), `perf-qnode2` (WROOM) and `h7-qnodes` (H7) |

The worktree paths all have the same length, which `abort_records`'
numbers depend on. Conformance for `v1` ran from the main checkout. The
H7's conformance ran in Renode (`--emulate`), not on the board, for both
versions.

The programs are in `tests/stress/`:

- `alloc_costs.goose` (new): what a 32-byte `malloc` and `free` are made
  of, and the cache's own alloc and free. `main` ran the branch's copy,
  which leaves out the cache's line where the build has no cache.
- `queue_costs.goose`: what a queue message costs (section 2). In `v1` and
  `v2` its `malloc_free_32` frees through the cache's `free`, so that line
  isn't comparable with `main`'s.
- `qnode_flow.goose` (new): `queue_2000`'s pattern, 17 times, with where
  each run's nodes came from.
- `qnode_stress.goose` (new): the cache under load.
- `sync_stress.goose`, `abort_records.goose`, `spawn_reclaim.goose`,
  `region_shrink.goose`: as in section 2.
