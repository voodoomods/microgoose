# Contained aborts and restarts on the Pico 2 W, before and after the fixes

The runs behind
[correctness items 11 and 12](../../../../docs/benchmarks/findings.md#correctness-issues-found-while-measuring).
Each log is one command's output, named `<what>-<build>-<n>.log`. The home
folder is shown as `~`, and PlatformIO's line for each file it compiles is
left out.

| build | the Pico 2 W port |
|---|---|
| `after` | `9bc1d26`'s, with both fixes |
| `before` (`contained_aborts`) | `9bc1d26`'s, with `ports/rp2350/platformio.ini` put back as at `a12f9e0`: the Pico SDK's mutex round `malloc` on again (`PICO_USE_MALLOC_MUTEX` not set to 0) |
| `before` (`monitor`) | `9bc1d26`'s, with `ports/rp2350/src/mg_rp2350.c` put back as at `a12f9e0`: the watchdog fed at every tick |

All of them were built from one worktree, with Goose v2026.5. The board
is a Raspberry Pi Pico 2 W on its own USB, COM9. The `after` logs and
`contained_aborts-before-1` were made again after the rest: the first
captures had a blank line after each console line, from Windows' line
endings, which the script that hides the home folder now undoes.

## The probe

`tests/stress/contained_aborts.goose` spawns 3,000 contained workers, one
after another. Each makes an out-of-bounds write, as the suite's faults
group does 20 times, and main waits for it with `thread_wait(id, why)`.
Every 500 workers it prints how many aborts it has caught and the free
heap, and at the end `caught N of 3000`.

```bash
microgoose run tests/stress/contained_aborts.goose --target pico2w --seconds 120
```

## The restart

`microgoose monitor` restarts the board's program with `picotool reboot`
and shows its console:

```bash
microgoose monitor --target pico2w --seconds 60
```

`monitor-after-1` ran just after `contained_aborts-after-3` had ended,
and `monitor-after-2` just after it. `monitor-before-1` ran just after
`monitor-before-run`, the probe built with that `before`.

## What they show

| logs | build | result |
|---|---|---|
| `contained_aborts-after-1` to `-3` | `after` | `caught 3000 of 3000`, with 451,724 bytes of heap free at the start and 450,812 at the end |
| `contained_aborts-before-1` to `-3` | `before` | `FreeRTOS assertion failed: ~/.platformio/packages/framework-picosdk-freertos/event_groups.c:332`, then `program ended by a fault`. In `-2` and `-3` it came after the first report (`at 0 caught 1`) and before the second: between the 2nd and the 500th abort. In `-1`, after `at 500 caught 501` and before `at 1000`. |
| `monitor-after-1`, `monitor-after-2` | `after` | the program restarted, ran the probe again and ended with `caught 3000 of 3000` |
| `monitor-before-run` | `before` (`monitor`) | `caught 3000 of 3000`: this build has the first fix |
| `monitor-before-1` | `before` (`monitor`) | the restart never came: `the Pico at COM9 doesn't answer` (exit 1) |

`microgoose run` puts the board in BOOTSEL mode to flash it, which the
watchdog doesn't hold up, so it works in every build here. Only the
restart of a running program goes through the watchdog.
