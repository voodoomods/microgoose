# event_wake with a trace (first fix, b5ba07f)

Why the first fix (d71528e) still had late wakes with a busy worker. The
build is b5ba07f with `trace.patch` applied (reverted afterwards). The
patch records, with the cycle counter, each step of the port's wait into a
512-entry ring: arming, the check, the take and what it returned, each
`wake_waiters` call, each SysTick, each switch into a task, and the
priority coming back down. `event_wake_trace.goose` and `.h` run the busy
sweep at three offsets, stop the ring at the first late wake, and dump it:

- region 0, 0..10 us after the tick (599 late wakes)
- region 1, the last 10 us before it (987)
- region 2, 992..994 us, main's band A (0)

`decoded.txt` is the console decoded with the scratch script that read it
(times in us from the late event's timestamp, at 400 cycles a us).

Region 0, at 3,982 ns after the tick: the event's interrupt comes at
+1.13 us, after the task armed its wait (-0.74) and before its check
(+2.00, empty), so the notification is pending; `ulTaskNotifyTake`
returns 1 at once (+3.19). Lowering the priority then yields, and the
spinner is switched in (+4.17). The task gets the CPU back at the next
tick (+996.86) and finds the event at +998.41.

Region 1, at 994,180 ns: the task was blocked, its interrupt switches to
it at once (+1.94), and it finds the event at +5.03. The SysTick at +6.01
hands the CPU to the spinner for its time slice before the program reads
`micros()`. That's time slicing
of the program, which `event_wake.goose` reports as `@slice`.
