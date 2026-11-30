# sync_stress on the H7, main and the runtime's locks, 2026-11-30

`tests/stress/sync_stress.goose` calls mg_sync.c's functions, so main can't
build it as it is. For main, `main_sync_stress.h` is `sync_stress.h` with
the `mg_*` calls defined as the port's own `pthread_*` functions. The
mutex test's `unlocks_that_woke` reads mg_sync's mutex word, so on main
it's always 0 and means nothing. Everything else compares.
The home folder is shown as `~`.

| log | built at | program |
|---|---|---|
| `main-1.log`, `main-2.log` | `52b6bb6` (main with the realloc fix) | `sync_stress.goose`, with `main_sync_stress.h` |
| `main-early.log` | `52b6bb6` | `main_sync_stress_early.goose`, which also prints each early timeout's length |
| `branch.log` | `b25e5ac` (the locks) | `sync_stress.goose` and `sync_stress.h` |

What they show (findings item 7):
- **Timed waits.** On main, 51 of 60 timed waits returned `ETIMEDOUT`
  before their deadline, in all three runs. In `main-early.log`, 1 ms
  waits ended after 114 to 999 µs, 3 ms waits after 2,142 to 2,996, and
  7 ms waits after 6,092 to 6,996. On the branch none ended early.
- **Three tasks taking turns.** A task woke out of turn 17, 17 and 13
  times on main, and 3,150 times on the branch.
